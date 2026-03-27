// vim: ts=4:sts=4:sw=4:et:tw=120
#include <memory>
#include <utility>
#include <vector>

#include "InfluxClient.h"

#include <Arduino.h>
#include <http_client.h>

static char invalidChars[] = "$&+,/:;=?@ <>#%{}|\\^~[]`";

namespace {
    char hexdigit(char c) {
        return "0123456789abcdef"[c & 0x0f];
    }

    String urlencode(const String &value) {
        size_t numInvalidChars = 0;
        for (size_t idx = 0; idx < value.length(); ++idx) {
            if (strchr(invalidChars, value[idx])) {
                numInvalidChars++;
            }
        }

        String ret;
        ret.reserve(value.length() + 2 * numInvalidChars);

        for (size_t idx = 0; idx < value.length(); ++idx) {
            if (strchr(invalidChars, value[idx])) {
                ret += "%";
                ret += hexdigit(value[idx] >> 4);
                ret += hexdigit(value[idx]);
            } else {
                ret += value[idx];
            }
        }

        return ret;
    }
} // anonymous namespace

InfluxClient::InfluxClient(
    const String &serverUrl, const String &db, const String &user, const String &password, const String &ssl_ca
)
    : _serverUrl(serverUrl)
    , _db(db)
    , _user(user)
    , _password(password)
    , _ssl_ca(ssl_ca)
    , _buffer()
    , _earliest_record_time(0) {}

bool InfluxClient::checkConnection() {
    String url = _serverUrl + "/ping?verbose=true&u=" + urlencode(_user) + "&p=" + urlencode(_password);

    HTTPClient client(_ssl_ca.c_str(), HTTP_GET, url.c_str());
    auto response = client.send();

    return response->status_code >= 200 && response->status_code < 300;
}

bool InfluxClient::addRecord(InfluxRecord record) {
    mico_utc_time_ms_t ts = record.getTime();
    _buffer.emplace_back(std::move(record));
    while (_buffer.size() > InfluxClient::BUFFER_SIZE) {
        _buffer.pop_front();
    }

    if (ts != 0 && (_earliest_record_time == 0 || _earliest_record_time > ts)) {
        _earliest_record_time = ts;
    }
}

influx_error_t InfluxClient::flush(bool force) {
    influx_error_t err = {
        .nsapi = NSAPI_ERROR_OK,
        .http = -1,
    };

    if (_buffer.size() <= 0) {
        return err;
    }

    if (!force && _buffer.size() < InfluxClient::BUFFER_SIZE
        && static_cast<time_t>(_earliest_record_time / 1000L) + MAX_INTERVAL >= time(nullptr)) {
        /* skipping submission, it isn't required yet */
        return err;
    }

    std::vector<String> data;
    data.reserve(_buffer.size());
    size_t body_size = 0;

    for (auto &&item: _buffer) {
        String record = item.toWireProtocol();
        body_size += record.length();
        body_size += 1; // newline
        data.emplace_back(std::move(record));
    }

    std::unique_ptr<char> body(new char[body_size + 1]);
    char *loc = body.get();
    for (auto &&item: data) {
        memcpy(loc, item.c_str(), item.length());
        loc += item.length();
        *loc++ = '\n';
    }
    *loc++ = '\0';

    String url = _serverUrl + "/write?db=" + urlencode(_db) + "&u=" + urlencode(_user) + "&p=" + urlencode(_password)
               + "&precision=ms";

    Serial.println();
    loc = body.get();
    for (size_t written = 0; written < body_size;) {
        int available = Serial.availableForWrite();
        if (available <= 0) {
            delay(10);
            continue;
        }

        size_t chunk = min(static_cast<size_t>(available), body_size - written);

        Serial.write(loc, chunk);
        loc += chunk;
        written += chunk;
    }

    HTTPClient client(_ssl_ca.c_str(), HTTP_POST, url.c_str());
    client.set_header("Content-Type", "text/plain");
    auto response = client.send(body.get(), body_size);
    err.nsapi = client.get_error();
    if (!response) {
        Serial.printf("Flush failed, client.send() returned nullptr\n");
        return err;
    }

    err.http = response->status_code;

    if (err.http >= 200 && err.http < 300) {
        _buffer.clear();
        _earliest_record_time = 0;
        Serial.printf("Flush successful: %d %s\n\n", err.http, response->status_message);
        return err;
    }

    if (err.http >= 400 && err.http < 500) {
        // There was a problem with our request, let's clear the current data
        // so we don't repeat the same request.
        _buffer.clear();
        _earliest_record_time = 0;
    }

    Serial.printf("Flush failed: %d %s\n", err.http, response->status_message);

    for (int written = 0; written < response->body_length;) {
        int available = Serial.availableForWrite();
        if (available <= 0) {
            delay(10);
            continue;
        }

        size_t chunk = min(available, response->body_length - written);

        Serial.write(response->body + written, chunk);
        written += chunk;
    }
    Serial.println();

    return err;
}
