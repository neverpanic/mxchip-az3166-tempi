// vim: ts=4:sts=4:sw=4:et:tw=120
#ifndef _INFLUX_CLIENT_H_
#define _INFLUX_CLIENT_H_

#include <ctime>
#include <deque>

#include <Arduino.h>

#include "InfluxRecord.h"

typedef struct {
    nsapi_error_t nsapi;
    int http;
} influx_error_t;

class InfluxClient {
    public:
        /**
         * Create a connection to an InfluxDB v1 server at the given serverUrl
         * to write points to the given database db. Use the given username and
         * password to connect. The given SSL CA will be used to authenticate
         * the server's certificate.
         */
        InfluxClient(
            const String &serverUrl, const String &db, const String &user, const String &password, const String &ssl_ca
        );

        /**
         * Check connection to server; returns true if the connection can
         * successfully be made, false otherwise.
         */
        bool checkConnection();

        /**
         * Add the given record to be written at a later point in time.
         */
        bool addRecord(InfluxRecord record);

        /**
         * Flush the buffer to the server if the buffer is over the submission
         * threshold or the last submission was longer ago than the submission
         * interval.
         *
         * Also flush the buffer immediately if force is specified as true.
         *
         * Returns an influx_error_t struct. If no attempt to submit data was
         * made, the nsapi member will be NSAPI_ERROR_OK, and the http member
         * will be -1. If an attempt to submit was success, the nsapi member
         * will again be NSAPI_ERROR_OK, and the http member will contain the
         * successfull HTTP response code, i.e., a number >= 200 and < 300. On
         * error, the nsapi member indicates the problem, or it is
         * NSAPI_ERROR_OK and the http response code indicated an error.
         */
        influx_error_t flush(bool force = false);

    private:
        const String &_serverUrl;
        const String &_db;
        const String &_user;
        const String &_password;
        const String &_ssl_ca;

        std::deque<InfluxRecord> _buffer;

        mico_utc_time_ms_t _earliest_record_time;

        /**
         * Number of records to store in a ringbuffer before submitting.
         */
        constexpr static size_t BUFFER_SIZE = 64;

        /**
         * Maximum wait time before attempting a submission to the server in
         * seconds.
         */
        constexpr static time_t MAX_INTERVAL = 2L * 60L;
};

#endif /* !defined(_INFLUX_CLIENT_H_) */
