#ifndef DBAPI_H
#define DBAPI_H

#include <Arduino.h>
#include <TimeLib.h>

struct DBdeparr {
	time_t    time;
	time_t    realTime;
	int16_t   delay;
	bool      cancelled;
	bool      missingCars;
	bool      highLoad;
	bool      special;      // special service ("Sonderfahrt"/replacement), different vehicle, times and reservations may not apply
	char      platform[8];
	char      newPlatform[8]; 
	char      target[50];
	char      product[12];
	uint16_t  line;
	char      textline[20]; //Apperently there are services like Bus 5/43, so no numeric value
	DBdeparr* next;
};

// One part of a connection: a ride (walk == false) or a walk between two stops
struct DBsection {
	time_t      time;           // scheduled departure
	time_t      realTime;
	int16_t     delay;          // departure delay in minutes
	time_t      arrival;        // scheduled arrival
	time_t      realArrival;
	int16_t     arrivalDelay;
	bool        walk;
	bool        cancelled;
	bool        missingCars;
	bool        highLoad;
	bool        special;
	char        origin[40];
	char        destination[40];
	char        platform[8];       // departure
	char        newPlatform[8];
	char        arrivalPlatform[8];
	char        newArrivalPlatform[8];
	char        target[50];        // direction of the service
	char        product[12];
	uint16_t    line;
	char        textline[20];
	DBsection*  next;
};

struct DBconnection {
	time_t        time;          // scheduled departure of the first section
	time_t        realTime;
	time_t        arrival;       // scheduled arrival of the last section
	time_t        realArrival;
	uint16_t      duration;      // minutes
	uint8_t       transfers;
	uint8_t       numSections;
	DBsection*    sections;      // first section, they are chained with next
	DBconnection* next;
};

struct DBstation {
	char       name[30];
	char       stationId[150];
	float      longitude;
	float      latitude;
	DBstation* next;
};

enum DBerror {
	DBERR_NONE,
	DBERR_REQ_FAILED,
	DBERR_RESP_INVALID,
	DBERR_NOSTATIONID,
	DBERR_DESERIALIZATION_FAILED,
	DBERR_NO_JSON_FOUND
};

enum DBproduct {
	PROD_ICE     = 1 <<  9,
	PROD_IC_EC   = 1 <<  8,
	PROD_IR      = 1 <<  7,
	PROD_RE      = 1 <<  6,
	PROD_S       = 1 <<  5,
	PROD_BUS     = 1 <<  4,
	PROD_SHIP    = 1 <<  3,
	PROD_U       = 1 <<  2,
	PROD_STB     = 1 <<  1,
	PROD_AST     = 1 <<  0
};

enum DBumlaut {
	REP_NONE,
	REP_AGFX,
	REP_UML
};

/**
 * The returned lists (stations, departures) are owned by the DBAPI object and are replaced by the next
 * call of the same kind, or released when the object is destroyed.
 */
class DBAPI {
	private:
		const char* host = "app.services-bahn.de";
		time_t parseTime(const char* t);
		int checkStatus(Stream& client);
		const char* knownStationName(uint32_t eva);
		const char* lookupStationName(uint32_t eva);
		void freeConnections();
		DBconnection* connections = NULL;
		DBdeparr*  deparr   = NULL;
		DBstation* stations = NULL;
		enum DBumlaut repum = REP_NONE;
		static const char* services[];
		DBerror err = DBERR_NONE;
	public:
		DBAPI();
		~DBAPI();
		// The result lists belong to the object, copying would free them twice
		DBAPI(const DBAPI&) = delete;
		DBAPI& operator=(const DBAPI&) = delete;
		DBstation* getStation(
			const char* name    = NULL,
			const char* address = NULL,
			uint8_t     num     =   10
		);
		DBstation* getStationByCoord(
			uint32_t latitude,
			uint32_t longitude,
			uint8_t  num         =  10,
			uint16_t maxDistance = 500
		);
		DBdeparr* getStationBoard(
			const char  type[8],
			const char* stationId,
			const char* target        = NULL,
			time_t      time          =    0,
			uint8_t     maxCount      =   20,
			uint8_t     maxDuration   =    1,
			uint16_t    productFilter = 1023
		);
		DBdeparr* getDepartures(
			const char* stationId,
			const char* target        = NULL,
			time_t      time          =    0,
			uint8_t     num           =   20,
			uint8_t     maxDuration   =    1,
			uint16_t    productFilter = 1023
		);
		DBdeparr* getArrivals(
			const char* stationId,
			const char* target        = NULL,
			time_t      time          =    0,
			uint8_t     num           =   20,
			uint8_t     maxDuration   =    1,
			uint16_t    productFilter = 1023
		);
		/**
		 * Searches connections between two stations. All kinds of transport are included.
		 * @param fromId   stationId of the start, from getStation(...)->stationId
		 * @param toId     stationId of the destination
		 * @param time     local time of the request, 0 for the time of TimeLib (must be set then)
		 * @param arrival  false: connections departing after time, true: arriving before time
		 * @param maxCount maximum of connections to return
		 * @return list of connections, NULL if there are none or an error occurred (see getError)
		 * @note the list belongs to the object, like the other lists it is replaced by the next call
		 */
		DBconnection* getConnections(
			const char* fromId,
			const char* toId,
			time_t      time     = 0,
			bool        arrival  = false,
			uint8_t     maxCount = 5
		);
		DBerror getError();
		/**
		 * Frees TLS buffers that are kept between requests (ESP8266 only, ~23 kB), e.g. for
		 * other HTTPS requests. They are allocated again by the next request. Does nothing on ESP32.
		 */
		void freeBuffers();
		// Output Adafruit GFX compatible Umlauts for default font
		void setAGFXOutput(bool gfx);
		void setUmlaut(enum DBumlaut uml);
};

#endif //DBAPI_H
