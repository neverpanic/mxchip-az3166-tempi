// vim: ts=4:sts=4:sw=4:et:tw=120
#include <InfluxClient.h>
#include <InfluxRecord.h>

#include <Arduino.h>

#include <AZ3166WiFi.h>
#include <AttachInterrupt.h>
#include <HTS221Sensor.h>
#include <LPS22HBSensor.h>
#include <SystemVariables.h>
#include <cstdio>
#include <mico_system.h>
#include <sys/time.h>
#include <time.h>

#include "influx-configuration.h"

/**
 * Time in milliseconds until the watchdog triggers, i.e., the maximum time a single iteration of loop() may take.
 */
static const float WATCHDOG_TIMEOUT = 90000.0f;

/**
 * Delay between measurements in microseconds after startup. The delay will automatically adjust based on the difference
 * in measurement values to provide higher resolution where it is required, but save bandwidth and storage otherwise.
 */
static const long INITIAL_DELAY = 1000;

/**
 * Maximum delay between measurements in microseconds.
 */
static const long MAX_DELAY = 20000;

/**
 * How long should we display the usage message on startup in seconds?
 */
static const long STARTUP_MESSAGE_TIME = 5;
/**
 * How long should the display be enabled on button press in seconds?
 */
static const long SCREEN_ENABLE_TIME = 10;

/**
 * Watchdog object, configured at the end of setup()
 */
static Watchdog watchdog;

/**
 * Board ID, "az-" followed by the MAC address without colons.
 */
static const char *boardID = nullptr;

/**
 * BOard ID, "az-" followed by the MAC address without colons, as String object.
 */
static String boardIDString;

/**
 * Whether to enable the display in the next iteration of the main loop; set by an interrupt handler, therefore declared
 * volatile.
 */
static volatile bool requestDisplayEnable = false;

/**
 * Time after which the welcome message with usage instructions should be removed. Set during setup().
 */
static mico_utc_time_ms_t displayWelcomeMessageUntil = 0;

/**
 * Boolean indicating whether the welcome message has been cleared using Screen.clean() to ensure no remnants remain
 * even if we don't write new content to some of the lines.
 */
static bool clearedWelcomeMessage = false;

/**
 * Boolean indicating whether the screen is currently blank, so we don't have to call Screen.clean() in every loop when
 * it is already blank.
 */
static bool screenCleared = false;

/**
 * Time after which the screen will be cleared to reduce brightness. Set to the current time + SCREEN_ENABLE_TIME when
 * button A is pressed.
 */
static mico_utc_time_ms_t displayEnabledUntil = 0;

/**
 * The result of one measurement.
 */
typedef struct measurement {
        float temperature;
        float humidity;
        float dewpoint;
        float pressure;
} measurement_t;

/**
 * Data from the last measurement to calculate a diff with a current measurement in order to adjust the sleep time.
 */
static measurement_t lastMeasurement = { 0 };

/**
 * I2C bus object used by the HTS221 and LPS22HB sensors.
 */
static DevI2C *i2c = nullptr;

/**
 * HTS221 temperature & humidity sensor.
 */
static HTS221Sensor *hts221 = nullptr;

/**
 * LPS22HB barometric pressure and temperature sensor. We don't use the temperature part, because it consistently
 * returns 2 degrees more then the HTS221, and I trust that one more.
 */
static LPS22HBSensor *lps22hb = nullptr;

/* Control objects for the various LEDs on the board, used to turn them all on during startup, and the WiFi LED off
 * after successful WiFi connection. */
static DigitalOut LedBuiltin(LED_BUILTIN);
static DigitalOut LedWifi(LED_WIFI);
static DigitalOut LedAzure(LED_AZURE);
static DigitalOut LedUser(LED_USER);

/**
 * InfluxDB client object to cache measurements and handle submission.
 */
static InfluxClient *client = nullptr;

namespace {

    /**
     * Absolute value for floats
     *
     * @param[in] val The value for which an absolute value is desired
     * @return The absolute value of the input
     */
    float fabs(float val) {
        if (val < 0.0f) {
            return -1 * val;
        }
        return val;
    }

    /**
     * Compute the waiting delay until the next measurement from the given previous measurement and the
     * current measurement.
     *
     * @param[inout] delayTime The current delay time to be adjusted
     * @param[in] last The last measurement results
     * @param[in] current The current measurement results
     */
    void adjustDelay(long &delayTime, const measurement_t &last, const measurement_t &current) {
        measurement_t diff = { .temperature = fabs(last.temperature - current.temperature),
                               .humidity = fabs(last.humidity - current.humidity),
                               .dewpoint = fabs(last.dewpoint - current.dewpoint),
                               .pressure = fabs(last.pressure - current.pressure) };

        if (diff.temperature > 0.5f || diff.humidity > 3.0f || diff.pressure > 0.5f) {
            // A diff of more than 0.5 °C, 2 %rH, 0.5 hPa in a few seconds, reset to fast querying
            delayTime = 0;
        } else if (diff.temperature > 0.25f) {
            // temperature is changing quickly, reduce wait time
            delayTime += map(static_cast<long>(diff.temperature * 100), 25, 50, -1000, -3000);
        } else if (diff.humidity > 1.5f) {
            // humidity is changing quickly, reduce wait time
            delayTime += map(static_cast<long>(diff.humidity * 100), 150, 300, -1000, -3000);
        } else if (diff.pressure > 0.2f) {
            // pressure is changing quickly, reduce wait time
            delayTime += map(static_cast<long>(diff.pressure * 100), 20, 50, -1000, -3000);
        } else {
            // everything seems to be smooth sailing, let's wait a bit longer
            long temperatureDelayTime = map(static_cast<long>(diff.temperature * 100), 0, 25, 1000, 250);
            long humidityDelayTime = map(static_cast<long>(diff.humidity), 0, 150, 1000, 250);
            long pressureDelayTime = map(static_cast<long>(diff.pressure), 0, 20, 1000, 250);

            delayTime += min(min(temperatureDelayTime, humidityDelayTime), pressureDelayTime);
        }
        delayTime = constrain(delayTime, 0, MAX_DELAY);

        // Serial.printf("delay changes from %ld ms to %ld ms\n", prevDelayTime, delayTime);
    }

    /**
     * Interrupt service routine attached to button A, enables the display in the next mainloop iteration.
     */
    void handlePinA(void) {
        requestDisplayEnable = true;
    }

    /**
     * Wrapper for a uint64_t time with error handling.
     */
    mico_utc_time_ms_t get_time() {
        mico_utc_time_ms_t t;

        OSStatus ret = mico_time_get_utc_time_ms(&t);
        if (ret != kNoErr) {
            Serial.print("mico_time_get_utc_time_ms() failed: ");
            Serial.println(ret);
            t = time(nullptr) * 1000L;
        }

        return t;
    }

} // namespace

void setup() {
    Serial.begin(115200);
    Serial.println();

    pinMode(USER_BUTTON_A, INPUT);
    pinMode(USER_BUTTON_B, INPUT);

    boardID = GetBoardID();
    boardIDString = String(boardID);
    Screen.print(0, boardID);
    Screen.print(1, "Press A to wake");
    Screen.print(2, "display.");
    Screen.print(3, "WiFi connecting.");

    Serial.println("Connecting to WiFi, please wait...");
    LedBuiltin = 1;
    LedAzure = 1;
    LedUser = 1;

    while (WiFi.begin() != WL_CONNECTED) {
        Serial.println("Failed to connect to WiFi. Hold B and press reset to configure WiFi.");
        char wifiMessage[16 + 1];
        for (int countdown = 10; countdown > 0; countdown--) {
            snprintf(wifiMessage, sizeof(wifiMessage), "WiFi failed...%02d", countdown);
            Screen.print(3, wifiMessage);
            Serial.print("Retrying in ");
            Serial.print(countdown);
            Serial.print(" seconds...");
            Serial.println();
            delay(1000);
        }
        Screen.print(3, "Retrying WiFi");
    }
    {
        char wifiLines[3][16 + 1];

        snprintf(wifiLines[0], sizeof(*wifiLines), "SSID %s", WiFi.SSID());
        snprintf(wifiLines[1], sizeof(*wifiLines), "RSSI %d dBm", WiFi.RSSI());
        snprintf(wifiLines[2], sizeof(*wifiLines), "%s", WiFi.localIP().get_address());

        Serial.println("WiFi connected:");
        for (int idx = 0; idx < 3; idx++) {
            Screen.print(idx + 1, wifiLines[idx]);
            Serial.println(wifiLines[idx]);
        }
        Serial.println();
    }

    LedBuiltin = 0;
    LedWifi = 0;
    LedAzure = 0;
    LedUser = 0;

    mico_utc_time_ms_t t = static_cast<mico_utc_time_ms_t>(time(nullptr)) * 1000L;
    OSStatus ret = mico_time_set_utc_time_ms(&t);
    if (ret != kNoErr) {
        Serial.print("mico_time_set_utc_time_ms() failed: ");
        Serial.println(ret);
    }

    displayWelcomeMessageUntil = get_time() + STARTUP_MESSAGE_TIME * 1000L;
    displayEnabledUntil = displayWelcomeMessageUntil + SCREEN_ENABLE_TIME * 1000L;

    i2c = new DevI2C(D14, D15);
    hts221 = new HTS221Sensor(*i2c);
    hts221->init(nullptr);
    hts221->enable();

    lps22hb = new LPS22HBSensor(*i2c);
    lps22hb->init(nullptr);

    attachInterrupt(USER_BUTTON_A, handlePinA, FALLING);

    client = new InfluxClient(INFLUX_SERVER, INFLUX_DB, INFLUX_USER, INFLUX_PASSWORD, INFLUX_CA);
    if (!client->checkConnection()) {
        Serial.println("Connection to InfluxDB server failed");
    }

    watchdog.configure(WATCHDOG_TIMEOUT);
}

void loop() {
    static long delayTime = INITIAL_DELAY;
    static mico_utc_time_ms_t nextRun = 0;

    watchdog.resetTimer();

    mico_utc_time_ms_t time_ms = get_time();
    if (requestDisplayEnable) {
        displayEnabledUntil = time_ms + SCREEN_ENABLE_TIME * 1000L;
        requestDisplayEnable = false;
        nextRun = time_ms;
    }

    if (!clearedWelcomeMessage && time_ms > displayWelcomeMessageUntil) {
        Screen.clean();
        clearedWelcomeMessage = true;
        screenCleared = true;
    }

    if (!screenCleared && time_ms > displayEnabledUntil) {
        Screen.clean();
        screenCleared = true;
    }

    if (nextRun > time_ms) {
        delay(200);
        return;
    }

    measurement_t measurement = { 0 };

    hts221->getTemperature(&measurement.temperature);
    hts221->getHumidity(&measurement.humidity);
    lps22hb->getPressure(&measurement.pressure);
    measurement.dewpoint
        = (243.04
           * (log(measurement.humidity / 100.0)
              + ((17.625 * measurement.temperature) / (243.04 + measurement.temperature)))
           / (17.625 - log(measurement.humidity / 100.0)
              - ((17.625 * measurement.temperature) / (243.04 + measurement.temperature))));

    InfluxRecord record(INFLUX_MEASUREMENT);
    record.addTag("sensor", boardIDString);
    record.setTime(time_ms);
    record.addField("temperature", measurement.temperature);
    record.addField("humidity", measurement.humidity, 1);
    record.addField("dewpoint", measurement.dewpoint);
    record.addField("pressure", measurement.pressure, 1);
    client->addRecord(std::move(record));
    influx_error_t err = client->flush();
    switch (err.nsapi) {
        case NSAPI_ERROR_NO_CONNECTION:
        case NSAPI_ERROR_NO_SOCKET:
        case NSAPI_ERROR_NO_ADDRESS:
        case NSAPI_ERROR_NO_SSID:
        case NSAPI_ERROR_DNS_FAILURE:
        case NSAPI_ERROR_DHCP_FAILURE:
        case NSAPI_ERROR_AUTH_FAILURE:
            /* Some kind of failure with the network, let's attempt to reconnect rather than fail. */
            while (WiFi.begin() != WL_CONNECTED) {
                char wifiMessage[16 + 1];
                for (int countdown = 10; countdown > 0; countdown--) {
                    snprintf(wifiMessage, sizeof(wifiMessage), "WiFi failed...%02d", countdown);
                    Screen.print(3, wifiMessage);
                    Serial.print("Retrying in ");
                    Serial.print(countdown);
                    Serial.print(" seconds...");
                    Serial.println();
                    delay(1000);
                }
                Screen.print(3, "Retrying WiFi");
            }
            // Return to trigger re-try
            return;
    }

    char tempString[16];
    char humidityString[16];
    char dewpointString[16];
    char pressureString[16];
    snprintf(tempString, sizeof(tempString), " T: %0.2f C", measurement.temperature);
    snprintf(humidityString, sizeof(humidityString), "rH: %0.1f %%", measurement.humidity);
    snprintf(dewpointString, sizeof(dewpointString), "Td: %0.2f C", measurement.dewpoint);
    snprintf(pressureString, sizeof(pressureString), " P: %0.1f hPa", measurement.pressure);

    if (clearedWelcomeMessage && time_ms <= displayEnabledUntil) {
        screenCleared = false;
        Screen.print(0, tempString);
        Screen.print(1, humidityString);
        Screen.print(2, dewpointString);
        Screen.print(3, pressureString);
    }

    union {
            iso8601_time_t iso_time;
            char buf[sizeof(iso8601_time_t) + 1];
    } iso_time;

    OSStatus ret = mico_time_convert_utc_ms_to_iso8601(time_ms, &iso_time.iso_time);
    iso_time.buf[sizeof(iso8601_time_t)] = '\0';
    if (ret != kNoErr) {
        Serial.print("mico_time_convert_utc_ms_to_iso8601 failed: ");
        Serial.println(ret);
    } else {
        /* The sub-second conversion of this function is bogus and does not produce correct results, let's re-do it. */
        uint16_t microseconds = static_cast<uint16_t>(time_ms % 1000);
        iso_time.iso_time.sub_second[0] = '0' + (microseconds / 100);
        iso_time.iso_time.sub_second[1] = '0' + ((microseconds % 100) / 10);
        iso_time.iso_time.sub_second[2] = '0' + (microseconds % 10);
        iso_time.iso_time.sub_second[3] = '0';
        iso_time.iso_time.sub_second[4] = '0';
        iso_time.iso_time.sub_second[5] = '0';
        Serial.print(iso_time.buf);
        Serial.print(" ");
    }

    adjustDelay(delayTime, lastMeasurement, measurement);
    lastMeasurement = measurement;

    Serial.printf(
        "%-16s %-16s %-16s %-16s next: %d ms\n", tempString, humidityString, dewpointString, pressureString, delayTime
    );

    nextRun = time_ms + delayTime;
    delay(200);
}
