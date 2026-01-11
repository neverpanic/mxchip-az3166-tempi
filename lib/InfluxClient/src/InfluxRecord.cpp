// vim: ts=4:sts=4:sw=4:et:tw=120
#include "InfluxRecord.h"

#include <cstdio>
#include <cstring>

#include "math.h"

namespace {

    static char escapeChars[] = "=\r\n\t ,";

    String escapeKey(const String &key, bool escapeEqual = true) {
        String ret;

        char c;
        char *d;
        const char *s = key.c_str();

        size_t n = 0;
        while ((c = *s++) != '\0') {
            if (strchr(escapeEqual ? escapeChars : escapeChars + 1, c)) {
                n++;
            }
        }

        ret.reserve(key.length() + n + 1);

        s = key.c_str();
        while ((c = *s++) != '\0') {
            if (strchr(escapeEqual ? escapeChars : escapeChars + 1, c)) {
                ret += '\\';
            }
            ret += c;
        }

        return ret;
    }

    String escapeValue(const char *value) {
        String ret;

        const char *s = value;
        char c;
        size_t n = 0;
        size_t len = 0;
        while ((c = *s++) != '\0') {
            len++;
            switch (c) {
                case '\\':
                case '"':
                    n++;
                    break;
            }
        }

        ret.reserve(len + n + 1);

        s = value;
        ret += '"';
        while ((c = *s++) != '\0') {
            switch (c) {
                case '\\':
                case '"':
                    ret += '\\';
                    break;
            }
            ret += c;
        }
        ret += '"';

        return ret;
    }

    String timeToMicrosecondString(mico_utc_time_ms_t time) {
        // ULLONG_MAX is at most 20 characters
        char buf[20 + 1];

        /* Unfortunately snprintf("%llu") is not supported on this platform, so
         * I guess we'll just have to do it the old fashioned way. */
        buf[20] = '\0';
        int idx = 19;
        while (time > 0) {
            if (idx < 0) {
                Serial.println("buffer overflow when converting unsigned long long timestamp to string, truncated!");
                break;
            }
            buf[idx--] = '0' + (time % 10);
            time /= 10;
        }

        return String(buf + (idx + 1));
    }

} // anonymous namespace

InfluxRecord::InfluxRecord(const String &measurement)
    : _measurement(measurement)
    , _time(0) {}

void InfluxRecord::addTag(const String &name, const String &value) {
    if (_tags.length() > 0) {
        _tags += ",";
    }

    String key = escapeKey(name);
    String val = escapeKey(value);

    size_t addedBytes = key.length() + val.length() + 1 + (_tags.length() > 0 ? 1 : 0);

    _tags.reserve(_tags.length() + addedBytes);
    if (_tags.length() > 0) {
        _tags += ",";
    }
    _tags += key;
    _tags += "=";
    _tags += val;
}

void InfluxRecord::addField(const String &name, float value, size_t decimals) {
    if (isnan(value)) {
        return;
    }

    String key = escapeKey(name);
    String val = String(value, decimals);

    size_t addedBytes = key.length() + val.length() + 1 + (_fields.length() > 0 ? 1 : 0);

    _fields.reserve(_fields.length() + addedBytes);
    if (_fields.length() > 0) {
        _fields += ",";
    }
    _fields += key;
    _fields += "=";
    _fields += val;
}

void InfluxRecord::setTime(mico_utc_time_ms_t time) {
    _time = time;
}

mico_utc_time_ms_t InfluxRecord::getTime() const {
    return _time;
}

String InfluxRecord::toWireProtocol() const {
    String line;

    String timestamp;
    if (_time > 0) {
        timestamp = timeToMicrosecondString(_time);
    }

    line.reserve(_measurement.length() + 1 + _tags.length() + 1 + _fields.length() + 1 + timestamp.length());

    line += _measurement;
    if (_tags.length() > 0) {
        line += ",";
        line += _tags;
    }

    line += " ";
    line += _fields;

    if (_time != 0) {
        line += " ";
        line += timestamp;
    }

    return line;
}
