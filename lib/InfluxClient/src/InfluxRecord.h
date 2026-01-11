// vim: ts=4:sts=4:sw=4:et:tw=120
#ifndef _INFLUX_RECORD_H_
#define _INFLUX_RECORD_H_

#include <Arduino.h>
#include <mico_system.h>

class InfluxRecord {
    public:
        /**
         * Create a new record to be written to the given measurement.
         */
        InfluxRecord(const String &measurement);

        /**
         * Add a tag=value pair to the given record.
         */
        void addTag(const String &name, const String &value);

        /**
         * Add the given field name with a float value to the record, while
         * retaining the given number of decimals of precision.
         */
        void addField(const String &name, float value, size_t decimals = 2);

        /**
         * Set the records's time to the given value.
         */
        void setTime(mico_utc_time_ms_t time);

        /**
         * Get the timestamp associated with this record.
         */
        mico_utc_time_ms_t getTime() const;

        /**
         * Convert the record to the InfluxDB wire protocol and return it.
         */
        String toWireProtocol() const;

    private:
        const String &_measurement;
        String _tags;
        String _fields;
        mico_utc_time_ms_t _time;
};

#endif _INFLUX_RECORD_H_ /* !defined(_INFLUX_RECORD_H_) */
