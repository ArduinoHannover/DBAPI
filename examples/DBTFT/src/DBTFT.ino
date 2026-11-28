#include <Arduino.h>
#include <DBAPI.h>
#include <WiFiUdp.h>
#include <NTPClient.h>
#include <TimeLib.h>

//#define BOARD_2432S028R //ESP32 + ILI9341 2.8" TFT
//#define USE_ST7798      //2432S028R with ST7798
#define AUTOCONFIG
#define ENABLEOTA
//#define DEBUG_BRIGHTNESS

#ifdef USE_ST7798
#include <Adafruit_ST7789.h>
#else
#include <Adafruit_ILI9341.h>
#endif

#ifdef AUTOCONFIG
	const char* apSSID = "DBTafel";
	const char* apPassword = "nichtPuenktlich";
	#include <LittleFS.h>
	#include <WiFiManager.h>
#else
	const char* ssid = "SSID";
	const char* password = "password";
#endif
#ifdef ENABLEOTA
	const char* otaPassword = "iliketrains";
	#include <ArduinoOTA.h>
#endif
// Automatic updates from the GitHub releases, only in builds of the release workflow: it generates
// fw_version.h with the tag of the release. Local builds don't have it and never update themselves.
#if defined(AUTOCONFIG) && __has_include("fw_version.h")
	#include "fw_version.h"
	#define AUTOUPDATE
	#define UPDATE_URL "https://github.com/ArduinoHannover/DBAPI/releases/"
	#ifdef ESP32
		#include <HTTPClient.h>
		#include <HTTPUpdate.h>
		#include <WiFiClientSecure.h>
		typedef WiFiClientSecure UpdateClient;
		#define UPDATER httpUpdate
		#define FW_VARIANT_PREFIX "CYD-"
	#else
		#include <ESP8266HTTPClient.h>
		#include <ESP8266httpUpdate.h>
		#include <WiFiClientSecureBearSSL.h>
		typedef BearSSL::WiFiClientSecure UpdateClient;
		#define UPDATER ESPhttpUpdate
		#define FW_VARIANT_PREFIX "ESP8266-"
	#endif
	// Name of the binary in the release, see the workflow
	#ifdef USE_ST7798
		#define FW_VARIANT FW_VARIANT_PREFIX "ST7798"
	#else
		#define FW_VARIANT FW_VARIANT_PREFIX "ILI9341"
	#endif
#endif
char fromStationName[40] = "Hannover Hbf";
uint16_t filter = PROD_RE | PROD_S;
int16_t timeOffset = 0; // minutes, shifts the requested time (walking distance to the station)

WiFiUDP ntpUDP;
NTPClient timeClient(ntpUDP, "pool.ntp.org");

#define COLOR_RED    0xF800
#define COLOR_WHITE  0xFFFF
#define COLOR_BLACK  0x0000
#define COLOR_BLUE   0x001F
#define COLOR_YELLOW 0xFFE0
#define COLOR_ORANGE 0xFBE0

// Optional view with large destinations, does interfere with platform when station names are longer
#ifndef ESP8266 // ESP8266 display output is too slow
#define SCROLLING_ENABLED
#endif
#define SCROLL_STALL      5
#define SCROLL_INTERVAL 400
#ifdef ESP32
#define TEXT_FILL
#endif

typedef struct {
	uint8_t  id;
	uint8_t  headerOffset;
	uint8_t  itemHeight;
	uint8_t  targetX;
	uint8_t  maxTextLength;
	uint8_t  maxEntries;
	uint16_t foregroundColor;
	uint16_t backgroundColor;
	uint16_t highlightColor;
	bool     canScroll;
} design_t;

enum designID {
	DESIGN_WIDE,
	DESIGN_DETAIL,
	DESIGN_LED,
	MAX_DESIGNS
};

design_t designs[] = {
	{
		DESIGN_WIDE,
		39,           //headerOffset
		18,           //itemHeight
		11 * 6 + 6,   //targetX
		13,           //maxTextLength
		11,           //maxEntries
		COLOR_WHITE,  //foreground
		COLOR_BLUE,   //background
		COLOR_YELLOW, //highlight
		true          //canScroll
	},
	{
		DESIGN_DETAIL,
		39,           //headerOffset
		18,           //itemHeight
		9 * 6 + 6,    //targetX
		30,           //maxTextLength
		11,           //maxEntries
		COLOR_WHITE,  //foreground
		COLOR_BLUE,   //background
		COLOR_YELLOW, //highlight
		false         //canScroll
	},
	{
		DESIGN_LED,
		21,           //headerOffset
		18,           //itemHeight
		4 * 12 + 6,   //targetX
		16,           //maxTextLength
		12,           //maxEntries
		COLOR_ORANGE, //foreground
		COLOR_BLACK,  //background
		COLOR_ORANGE, //highlight
		true          //canScroll
	}
};

design_t* activeDesign = &designs[0];

DBAPI db;
DBstation* fromStation;
DBdeparr* da = NULL;
DBdeparr* departure = NULL;
time_t tdst;
uint32_t nextCheck;
uint32_t nextTime;
uint32_t nextScroll;
uint32_t nextBrightness;
uint32_t scroll;
time_t old_time;
bool updateInhibit = false;
#ifdef AUTOUPDATE
bool autoUpdateEnabled = true;
uint32_t nextUpdateCheck = 60000; // one minute after boot, then daily
#endif
#ifdef SCROLLING_ENABLED
bool scrollingEnabled = true;
#else
bool scrollingEnabled = false;
#endif
uint16_t currentBrightness = 0;
uint8_t  rotation = 1;
uint8_t  failedConnection = 0;
uint8_t  failedUpdates = 0;
char     errorMessage[50];

#ifdef BOARD_2432S028R
	#define HSPI_SCLK 14
	#define HSPI_MISO 12
	#define HSPI_MOSI 13
	#define TFT_DC  2
	#define TFT_CS 15
	#define TFT_BL 21
	#define LDR_IN 34
	// GT36516 LDR -> GND, 1M Pullup, 1M Pulldown
	// 1V dark
	// 0V bright
#else
	#define HSPI_SCLK 14
	#define HSPI_MISO 12
	#define HSPI_MOSI 13
	#define TFT_DC 16
	#define TFT_CS 15
	#define TFT_BL  5
	#define LDR_IN A0 // optional LDR
#endif
#define BUT_IN 0
#define MIN_BRIGHTNESS   2
#define MAX_BRIGHTNESS 255 // Nothing above noteworthy
#ifdef ESP32
	SPIClass* hspi = new SPIClass(HSPI);
#ifdef USE_ST7798
	Adafruit_ST7789 tft = Adafruit_ST7789(hspi, TFT_CS, TFT_DC, -1);
#else
	Adafruit_ILI9341 tft = Adafruit_ILI9341(hspi, TFT_DC, TFT_CS);
#endif
#else
#ifdef USE_ST7798
	Adafruit_ST7789 tft = Adafruit_ST7789(TFT_CS, TFT_DC, -1);
#else
	Adafruit_ILI9341 tft = Adafruit_ILI9341(TFT_CS, TFT_DC);
#endif
#endif

#ifndef LDR_IN
#define LDR_IN -1
#endif

int8_t ldr_pin = LDR_IN;

#ifdef AUTOCONFIG
#endif

time_t getNtpTime() {
	return timeClient.getEpochTime();
}

void drawStaticContent() {
	tft.fillScreen(activeDesign->backgroundColor);
	tft.setTextColor(activeDesign->foregroundColor);
	tft.setTextSize(2);
	switch (activeDesign->id) {
	case DESIGN_WIDE:
	case DESIGN_DETAIL:
		tft.setCursor(11 * 6 + 6, 2);
		tft.print(fromStationName);
		tft.fillRect(0, 18, tft.width(), 18, activeDesign->highlightColor);
		tft.setTextColor(activeDesign->backgroundColor);
		tft.setCursor(2, 20);
		tft.print("Zeit");
		tft.setCursor(activeDesign->targetX, 20);
		tft.print("Nach");
		tft.setCursor(tft.width() - 7 * 6 * 2, 20);
		tft.print("Gleis");
		break;
	case DESIGN_LED:
		tft.setCursor(0, 2);
		tft.print(fromStationName);
	}
}

void drawTime() {
	tft.setTextColor(activeDesign->foregroundColor);
	tft.setTextSize(2);
	switch (activeDesign->id) {
		case DESIGN_WIDE:
		case DESIGN_DETAIL:
			tft.setCursor(2, 2);
			tft.fillRect(2, 2, 5 * 6 * 2 , 16, activeDesign->backgroundColor);
			break;
		case DESIGN_LED:
			tft.setCursor(tft.width() - 5 * 12, 2);
			tft.fillRect(tft.width() - 5 * 12, 2, 5 * 6 * 2 , 16, activeDesign->backgroundColor);
	}
	if (hour(tdst) < 10) tft.write('0');
	tft.print(hour(tdst));
	tft.write(':');
	if (minute(tdst) < 10) tft.write('0');
	tft.print(minute(tdst));
	old_time = tdst;
}

bool drawDeparture(DBdeparr* departure, uint16_t &pos) {
	Serial.println("Drawing next departure.");
	char buf[10];
	// Next drawn item would be at least partially out of frame
	if (pos + activeDesign->itemHeight - 2 > tft.height()) return false;
	switch (activeDesign->id) {
		case DESIGN_WIDE:
		case DESIGN_DETAIL: {
			switch (activeDesign->id) {
			case DESIGN_DETAIL:
				tft.fillRect(0, pos - 1, 9 * 6 + 4 , 17, activeDesign->foregroundColor);
			default:
				tft.fillRect(0, pos - 1, 11 * 6 + 4 , 17, activeDesign->foregroundColor);
			}
			tft.setTextColor(activeDesign->backgroundColor);
			tft.setTextSize(1);
			tft.setCursor(2, pos);
			snprintf(buf, sizeof(buf), "%02d:%02d", hour(departure->time), minute(departure->time));
			tft.print(buf);
			if (activeDesign->id != DESIGN_DETAIL) {
				if (!departure->cancelled && departure->delay) {
					tft.print(" +");
					tft.print(departure->delay);
				}
				if (departure->missingCars) {
					const uint8_t missingCars[] = {
						0b00000111,
						0b00000000,
						0b11111111,
						0b10000001,
						0b11111111,
						0b11111111,
						0b11000011
					};
					tft.drawBitmap(11 * 6 - 5, pos + 8, missingCars, 8, 7, activeDesign->backgroundColor);
				} else if (departure->highLoad) {
					const uint8_t highLoad[] = {
						0b01000010,
						0b11100111,
						0b01000010,
						0b00000000,
						0b11100111,
						0b11100111,
						0b11100111
					};
					tft.drawBitmap(11 * 6 - 5, pos + 8, highLoad, 8, 7, activeDesign->backgroundColor);
				}
			}
			tft.setCursor(2, pos + 8);
			tft.print(departure->product);
			if (strcmp("", departure->textline)) {
				tft.write(' ');
				tft.print(departure->textline);
			}
			tft.setTextColor(activeDesign->foregroundColor);
			if (activeDesign->id == DESIGN_DETAIL) {
				tft.fillRect(9 * 6 + 4, pos - 1, tft.width(), 17, activeDesign->backgroundColor);
				tft.setCursor(9 * 6 + 6, pos);
				tft.setTextSize(1);
				if (departure->special) {
					tft.setTextColor(activeDesign->highlightColor);
				}
				tft.print(departure->target);

				tft.setTextColor(activeDesign->highlightColor);
				tft.setCursor(9 * 6 + 6, pos + 8);
				if (departure->cancelled) {
					tft.print("Fahrt f\x84llt aus");
					tft.drawFastHLine(9 * 6 + 6, pos + 3, strlen(departure->target) * 6 - 1, activeDesign->foregroundColor);
				} else if (departure->delay) {
					tft.print("ca. ");
					tft.print(departure->delay);
					tft.print(" Minuten sp\x84ter");
				}
			} else {
				tft.fillRect(11 * 6 + 4, pos - 1, tft.width(), 17, activeDesign->backgroundColor);
				printScroll(departure->target, pos, true, departure->cancelled, departure->special);
			}
			tft.setTextColor(activeDesign->foregroundColor);
			tft.setTextSize(2);
			tft.setCursor(tft.width() - 7 * 6 * 2, pos);
			if (strcmp("", departure->newPlatform) && strcmp(departure->platform, departure->newPlatform)) {
				tft.setTextColor(activeDesign->highlightColor);
				//tft.print("->");
				tft.print(departure->newPlatform);
			} else {
				tft.print(departure->platform);
			}
			break;
		}
		case DESIGN_LED:
			tft.fillRect(0, pos - 1, tft.width(), 17, activeDesign->backgroundColor);
			tft.setTextColor(activeDesign->foregroundColor);
			tft.setTextSize(2);
			tft.setCursor(2, pos);
			const char padding[] = "   ";
			//snprintf(buf, sizeof(buf), "%*.*s%s", 3, 3, padding, departure->textline);
			snprintf(buf, 5, "% 4s", departure->textline);
			//buf[4] = 0;
			tft.print(buf);
			printScroll(departure->target, pos, true, departure->cancelled, departure->special);
			tft.setCursor(tft.width() - 5 * 12, pos);
			snprintf(buf, sizeof(buf), "%02d:%02d", hour(departure->realTime), minute(departure->realTime));
			tft.print(buf);
			break;
	}
	pos += activeDesign->itemHeight;
	return true;
}

void printScroll(String text, uint16_t y, bool force, bool cancelled, bool special) {
	// Special services (other vehicle, times, reservations) are highlighted, not possible in the LED design
	// as its highlight color is the same as the text
	uint16_t color = special && activeDesign->id != DESIGN_LED ? activeDesign->highlightColor : activeDesign->foregroundColor;
#ifdef TEXT_FILL
	tft.setTextColor(color, activeDesign->backgroundColor);
#else // TEXT_FILL
	tft.setTextColor(color);
#endif // TEXT_FILL
	tft.setTextSize(2);
	if (text.length() > activeDesign->maxTextLength || force) {
		uint32_t p = 0;
		if (scrollingEnabled && activeDesign->canScroll) {
			p = scroll;
			int16_t ts = text.length() - activeDesign->maxTextLength;
			if (ts < 0) {
				ts = 0;
			}
			uint32_t to_scroll = ts;
			p %= to_scroll * 2 + SCROLL_STALL * 2;
			if (p <= to_scroll) {
				if (!force && p == 0) return; // do not update 0 position
			} else if (p <= to_scroll + SCROLL_STALL) {
				p = to_scroll;
				if (!force) return; // do not update on stall, if no update is forced
			} else if (p <= to_scroll * 2 + SCROLL_STALL) {
				p = SCROLL_STALL + to_scroll * 2 - p;
			} else {
				p = 0;
				if (!force) return; // do not update on stall, if no update is forced
			}
		} else {
			if (!force) return;
		}
#ifndef TEXT_FILL
		tft.fillRect(activeDesign->targetX - 2, y - 1, activeDesign->maxTextLength * 6 * 2, activeDesign->itemHeight, activeDesign->backgroundColor);
#endif // TEXT_FILL
		tft.setCursor(activeDesign->targetX, y);
		text = text.substring(p, p + activeDesign->maxTextLength);
		tft.print(text);
		switch (activeDesign->id) {
		case DESIGN_WIDE:
		case DESIGN_LED:
			if (cancelled) {
				uint8_t len = text.length();
				tft.drawFastHLine(activeDesign->targetX, y + 6, (len * 6 - 1) * 2, activeDesign->foregroundColor);
				tft.drawFastHLine(activeDesign->targetX, y + 7, (len * 6 - 1) * 2, activeDesign->foregroundColor);
			}
			break;
		default:
			break;
		}
	}
}

#ifdef AUTOUPDATE
// true if tag a (vX.Y.Z) is newer than b. A letter behind the patch number is a later release
// of the same version: v3.3.1 < v3.3.1a < v3.3.1b < v3.3.2
bool isNewerVersion(const char* a, const char* b) {
	int va[3] = {0, 0, 0}, vb[3] = {0, 0, 0};
	char sa = 0, sb = 0;
	sscanf(a, "v%d.%d.%d%c", &va[0], &va[1], &va[2], &sa);
	sscanf(b, "v%d.%d.%d%c", &vb[0], &vb[1], &vb[2], &sb);
	for (uint8_t i = 0; i < 3; i++) {
		if (va[i] != vb[i]) return va[i] > vb[i];
	}
	return (isalpha(sa) ? sa : 0) > (isalpha(sb) ? sb : 0);
}

void showUpdateMessage(const String& text, uint16_t background) {
	tft.fillScreen(background);
	tft.setTextColor(COLOR_WHITE);
	tft.setCursor(0, 0);
	tft.setFont();
	tft.setTextSize(2);
	tft.println(text);
}

/**
 * Checks the latest release on GitHub and installs the binary for this board if it is newer.
 * The device restarts after a successful update.
 * Note: The server certificate is not checked (like for the DB API), anyone who can redirect
 * the traffic could provide a modified binary.
 * @return false if the latest release could not be determined, to retry earlier
 */
bool checkForUpdate() {
	db.freeBuffers(); // ESP8266: not enough memory for two TLS connections
	UpdateClient client;
	client.setInsecure();
	// /releases/latest redirects to /releases/tag/<tag>, saves parsing the API's JSON
	String tag;
	{
		HTTPClient http;
		const char* headers[] = {"Location"};
		http.collectHeaders(headers, 1);
		http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
		http.setTimeout(10000);
		if (http.begin(client, UPDATE_URL "latest") && http.GET() == HTTP_CODE_FOUND) {
			String location = http.header("Location");
			tag = location.substring(location.lastIndexOf('/') + 1);
		}
		http.end();
	}
	Serial.print("Latest release: ");
	Serial.println(tag);
	if (!tag.length()) {
		return false;
	}
	if (!isNewerVersion(tag.c_str(), AUTOUPDATE_VERSION)) {
		return true;
	}
	updateInhibit = true;
	showUpdateMessage("Update auf\n" + tag + "...", COLOR_BLACK);
	UPDATER.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
	UPDATER.rebootOnUpdate(true);
	t_httpUpdate_return result = UPDATER.update(client, String(UPDATE_URL "download/") + tag + "/" FW_VARIANT ".bin");
	// Only reached if it failed
	Serial.print("Update failed: ");
	Serial.println(UPDATER.getLastErrorString());
	showUpdateMessage("Update fehlgeschlagen", COLOR_RED);
	delay(5000);
	updateInhibit = false;
	drawStaticContent();
	nextCheck = 0;
	return true;
}
#endif

#ifdef ENABLEOTA
void updateStarted() {
	updateInhibit = true;
	Serial.println("Update started...");
	tft.fillScreen(COLOR_BLACK);
	tft.setTextColor(COLOR_WHITE);
	tft.setCursor(0, 0);
	tft.setFont();
	tft.setTextSize(2);
	tft.println("Update...");
}
#endif

#ifdef AUTOCONFIG
WiFiManager wifiManager;
WiFiManagerParameter stationNameParameter("stationName", "Stationsname", fromStationName, sizeof(fromStationName));
#ifdef ESP8266
WiFiManagerParameter ldrParameter("ldrpin", "Lichtsensor (-1 zum Deaktivieren, 17 sonst)", String(ldr_pin).c_str(), 2);
#else
WiFiManagerParameter ldrParameter("ldrpin", "Lichtsensor (-1 zum Deaktivieren, CYD z.B. 34 zum Aktivieren)", String(ldr_pin).c_str(), 2);
#endif
// Checkbox for the portal. Checked boxes send their value (1), unchecked ones send nothing, so the
// value is empty then. The state is shown with the checked attribute, refreshParameters() sets it.
class CheckboxParameter : public WiFiManagerParameter {
	private:
		bool checked;
		String fullLabel;
	public:
		// lineBreak: the next field starts with a label, which would end up in the same line
		CheckboxParameter(const char* id, const char* label, bool state, bool lineBreak = false) :
			WiFiManagerParameter(id, label, "1", 1, "", WFM_LABEL_AFTER), checked(state) {
			if (lineBreak) {
				fullLabel = String(label) + "</label><br/><label>";
				_label = fullLabel.c_str();
			}
		}
		void set(bool state) {
			checked = state;
			setValue("1", 1);
		}
		bool isChecked() const { return getValue()[0] == '1'; }
		const char* getCustomHTML() const override {
			return checked ? "type='checkbox' style='width:auto' checked" : "type='checkbox' style='width:auto'";
		}
};

CheckboxParameter rotationParameter("rotation", "Display kopf&uuml;ber (Rotation 3)", rotation == 3, true);

// Drop down for the design. WiFiManager only knows input fields, so the field is a hidden one, the
// drop down closes its tag and takes the selected value over.
const char* designNames[] = {"Breit", "Detail (lange Ziele)", "LED-Anzeige"};
static_assert(sizeof(designNames) / sizeof(designNames[0]) == MAX_DESIGNS, "Name for every design needed");
class DesignParameter : public WiFiManagerParameter {
	private:
		String html;
	public:
		DesignParameter() : WiFiManagerParameter("design", "Design", "0", 2, "", WFM_LABEL_BEFORE) {}
		void set(uint8_t design) {
			setValue(String(design).c_str(), 2);
			html = "type='hidden'><select onchange=\"document.getElementById('design').value=this.value\">";
			for (uint8_t i = 0; i < MAX_DESIGNS; i++) {
				html += String("<option value='") + i + "'" + (i == design ? " selected" : "") + ">" + designNames[i] + "</option>";
			}
			html += "</select><span";
		}
		const char* getCustomHTML() const override { return html.c_str(); }
};

#ifdef SCROLLING_ENABLED
CheckboxParameter scrollingParameter("scrolling", "Lange Stationen scrollen", scrollingEnabled, true);
#endif
DesignParameter designParameter;
WiFiManagerParameter offsetParameter("offset", "Zeitversatz in Minuten (z.B. 10 f&uuml;r Fahrten ab in 10 Minuten, auch negativ)", "0", 4, "type='number' step='1' min='-999' max='999'");
CheckboxParameter filterICEParameter("filterICE", "Hochgeschwindigkeitsz&uuml;ge", filter & PROD_ICE);
CheckboxParameter filterICECParameter("filterICEC", "Intercity- und Eurocityz&uuml;ge", filter & PROD_IC_EC);
CheckboxParameter filterIRParameter("filterIR", "Interregio- und Schnellz&uuml;ge", filter & PROD_IR);
CheckboxParameter filterREParameter("filterRE", "Nahverkehr, sonstige Z&uuml;ge", filter & PROD_RE);
CheckboxParameter filterSParameter("filterS", "S-Bahnen", filter & PROD_S);
CheckboxParameter filterBUSParameter("filterBUS", "Busse", filter & PROD_BUS);
CheckboxParameter filterSHIPParameter("filterSHIP", "Schiffe", filter & PROD_SHIP);
CheckboxParameter filterUParameter("filterU", "U-Bahnen", filter & PROD_U);
CheckboxParameter filterSTBParameter("filterSTB", "Stra&szlig;enbahnen", filter & PROD_STB);
CheckboxParameter filterASTParameter("filterAST", "Anrufpflichtige Verkehre", filter & PROD_AST);
#ifdef AUTOUPDATE
CheckboxParameter autoUpdateParameter("autoUpdate", "Automatische Updates", true);
#endif
bool shouldSaveConfig = false;

void configModeCallback (WiFiManager *myWiFiManager) {
	if (strlen(errorMessage)) {
		tft.fillScreen(COLOR_RED);
	} else {
		tft.fillScreen(COLOR_BLACK);
	}
	tft.setTextColor(COLOR_WHITE);
	tft.setFont();
	tft.setTextSize(2);
	tft.setCursor(0, 0);
	if (strlen(errorMessage)) {
		tft.println(errorMessage);
	}
	tft.println("Zur Konfiguration mit\nAccess-Point verbinden:");
	tft.println(apSSID);
	tft.println(apPassword);
	if (WiFi.isConnected()) {
		tft.println("Oder im lokalen WLAN:");
		tft.println(WiFi.localIP());
	}
}

void failedConfig() {
	tft.fillScreen(COLOR_RED);
	tft.setTextColor(COLOR_WHITE);
	tft.setTextSize(2);
	tft.setCursor(0, 0);
	tft.println("WLAN Verbindung fehl\n-geschlagen");
	tft.println("Konfiguration nicht\nerfolgt");
	tft.print("Starte neu...");
	delay(5000);
	ESP.restart();
	delay(5000);
}

void saveConfigCallback () {
	shouldSaveConfig = true;
	Serial.println("New data to save");
}

// Called when only the settings were saved, without new WLAN credentials
void saveParamsCallback () {
	saveConfigCallback();
	wifiManager.stopConfigPortal(); // the settings are applied after the portal returned
}

void readParams() {
	Serial.println("Reading saved Paramters.");
	if (LittleFS.exists("/station")) {
		File f = LittleFS.open("/station", "r");
		if (f) {
			uint8_t i = 0;
			while (f.available() && i < sizeof(fromStationName)) {
				fromStationName[i++] = f.read();
			}
			if (i < sizeof(fromStationName))
			fromStationName[i] = 0;
			if (!fromStationName[0]) {
				strcpy(fromStationName, "Hannover Hbf"); // empty file, the API rejects an empty search
			}
		} else {
			Serial.println("File /station not open");
		}
	} else {
		Serial.println("File /station not found");
	}
	if (LittleFS.exists("/rotation")) {
		File f = LittleFS.open("/rotation", "r");
		if (f) {
			uint8_t r = f.read() - '0';
			if (r == 1 || r == 3) {
				rotation = r;
			}
		} else {
			Serial.println("File /rotation not open");
		}
	} else {
		Serial.println("File /rotation not found");
	}
	if (LittleFS.exists("/ldr")) {
		File f = LittleFS.open("/ldr", "r");
		if (f) {
			ldr_pin = f.readString().toInt();
		} else {
			Serial.println("File /ldr not open");
		}
	} else {
		Serial.println("File /ldr not found");
	}
#ifdef SCROLLING_ENABLED
	if (LittleFS.exists("/scrolling")) {
		File f = LittleFS.open("/scrolling", "r");
		if (f) {
			scrollingEnabled = f.read();
		} else {
			Serial.println("File /scrolling not open");
		}
	} else {
		Serial.println("File /scrolling not found");
	}
#endif
	if (LittleFS.exists("/design")) {
		File f = LittleFS.open("/design", "r");
		if (f) {
			uint8_t d = f.read();
			if (d < MAX_DESIGNS) {
				activeDesign = &designs[d];
			}
		} else {
			Serial.println("File /design not open");
		}
	} else {
		Serial.println("File /design not found");
	}
	if (LittleFS.exists("/filter")) {
		File f = LittleFS.open("/filter", "r");
		if (f) {
			String s = f.readString();
			long val = s.toInt();
			if (val > 0 && val <= 1023) {
				filter = val;
			} else {
				Serial.print("Invalid filter value: ");
				Serial.print(s);
				Serial.print(" / ");
				Serial.println(val);
			}
		} else {
			Serial.println("File /filter not open");
		}
	} else {
		Serial.println("File /filter not found");
	}
	if (LittleFS.exists("/offset")) {
		File f = LittleFS.open("/offset", "r");
		if (f) {
			long v = f.readString().toInt(); // constrain() would evaluate this more than once
			timeOffset = constrain(v, -999, 999);
		}
	}
#ifdef AUTOUPDATE
	if (LittleFS.exists("/autoupdate")) {
		File f = LittleFS.open("/autoupdate", "r");
		if (f) {
			autoUpdateEnabled = f.read() != '0';
		}
	}
#endif
	Serial.println("Done loading settings.");
}

// Shows the current settings in the portal, WiFiManager empties the fields on invalid requests
void refreshParameters() {
	stationNameParameter.setValue(fromStationName, sizeof(fromStationName));
	rotationParameter.set(rotation == 3);
	ldrParameter.setValue(String(ldr_pin).c_str(), 2);
#ifdef SCROLLING_ENABLED
	scrollingParameter.set(scrollingEnabled);
#endif
	designParameter.set(activeDesign->id);
	offsetParameter.setValue(String(timeOffset).c_str(), 4);
	filterICEParameter.set(filter & PROD_ICE);
	filterICECParameter.set(filter & PROD_IC_EC);
	filterIRParameter.set(filter & PROD_IR);
	filterREParameter.set(filter & PROD_RE);
	filterSParameter.set(filter & PROD_S);
	filterBUSParameter.set(filter & PROD_BUS);
	filterSHIPParameter.set(filter & PROD_SHIP);
	filterUParameter.set(filter & PROD_U);
	filterSTBParameter.set(filter & PROD_STB);
	filterASTParameter.set(filter & PROD_AST);
#ifdef AUTOUPDATE
	autoUpdateParameter.set(autoUpdateEnabled);
#endif
}

// Closing the config portal switches the WLAN mode, which loses the IPv6 setting. If only the settings were
// saved, the WLAN stays disconnected too, WiFiManager reconnects only with new credentials.
void restoreWiFi() {
	if (WiFi.status() != WL_CONNECTED) {
		WiFi.reconnect();
		for (uint8_t i = 0; i < 50 && WiFi.status() != WL_CONNECTED; i++) {
			delay(200);
		}
	}
#ifdef ESP32
	WiFi.enableIPv6();
	WiFi.setSleep(false);
	// The API is at times only reachable via IPv6, give the network a moment to provide the addresses
	for (uint8_t i = 0; i < 40 && !WiFi.STA.hasGlobalIPv6() && (i < 10 || WiFi.STA.hasLinkLocalIPv6()); i++) {
		delay(100);
	}
#endif
}

bool doReconfig() {
	refreshParameters(); // may be empty after an invalid request
	bool state = wifiManager.startConfigPortal(apSSID, apPassword);
	restoreWiFi();
	afterConfigCallback();
	drawStaticContent();
	updateInhibit = false;
	nextCheck = 0;
	errorMessage[0] = 0; // delete error message, set next time if neccessary
	return state;
}

void checkConfigRequest() {
	if (!digitalRead(BUT_IN)) {
		doReconfig();
	}
}

void afterConfigCallback() {
	if (shouldSaveConfig && stationNameParameter.getValue()[0] == 0) {
		// e.g. a GET on /wifisave without parameters, WiFiManager then empties all fields
		Serial.println("Empty configuration ignored");
		shouldSaveConfig = false;
		refreshParameters();
		return;
	}
	if (shouldSaveConfig) {
		shouldSaveConfig = false;
		{
			strncpy(fromStationName, stationNameParameter.getValue(), sizeof(fromStationName));
			Serial.print("Stationsname gesetzt: ");
			Serial.println(fromStationName);
			File f = LittleFS.open("/station", "w");
			f.print(fromStationName);
			f.close();
			fromStation = db.getStation(fromStationName);
		}
		uint8_t r = rotationParameter.isChecked() ? '3' : '1';
		{
			rotation = r - '0';
			File f = LittleFS.open("/rotation", "w");
			f.write(r);
			f.close();
			tft.setRotation(rotation);
			Serial.print("Rotation gesetzt: ");
			Serial.println(rotation);
		}
		ldr_pin = atoi(ldrParameter.getValue());
		{
			File f = LittleFS.open("/ldr", "w");
			f.print(ldrParameter.getValue());
			f.close();
		}
#ifdef SCROLLING_ENABLED
		scrollingEnabled = scrollingParameter.isChecked();
		{
			File f = LittleFS.open("/scrolling", "w");
			f.write(scrollingEnabled);
			f.close();
		}
#endif
		uint8_t d = atoi(designParameter.getValue());
		if (d < MAX_DESIGNS) {
			File f = LittleFS.open("/design", "w");
			f.write(d);
			f.close();
			activeDesign = &designs[d];
		}
		int off = atoi(offsetParameter.getValue());
		timeOffset = constrain(off, -999, 999);
		{
			File f = LittleFS.open("/offset", "w");
			f.print(timeOffset);
			f.close();
			Serial.print("Zeitversatz gesetzt: ");
			Serial.println(timeOffset);
		}
#ifdef AUTOUPDATE
		autoUpdateEnabled = autoUpdateParameter.isChecked();
		{
			File f = LittleFS.open("/autoupdate", "w");
			f.write(autoUpdateEnabled ? '1' : '0');
			f.close();
		}
#endif
		uint16_t val =
			filterICEParameter.isChecked() * PROD_ICE |
			filterICECParameter.isChecked() * PROD_IC_EC |
			filterIRParameter.isChecked() * PROD_IR |
			filterREParameter.isChecked() * PROD_RE |
			filterSParameter.isChecked() * PROD_S |
			filterBUSParameter.isChecked() * PROD_BUS |
			filterSHIPParameter.isChecked() * PROD_SHIP |
			filterUParameter.isChecked() * PROD_U |
			filterSTBParameter.isChecked() * PROD_STB |
			filterASTParameter.isChecked() * PROD_AST;
		if (val > 0) {
			File f = LittleFS.open("/filter", "w");
			f.print(val);
			f.close();
			filter = val;
			Serial.print("Filter gesetzt: ");
			Serial.println(filter);
		} else {
			Serial.print("Filter setzen fehlgeschlagen: ");
			Serial.println(val);
		}
		refreshParameters(); // the portal shows the state of the checkboxes the next time
	} else {
		Serial.println("Nicht speichern.");
	}
}
#endif

void setup() {
	Serial.begin(115200);
#ifdef ESP32
	//hspi->begin();
	hspi->begin(HSPI_SCLK, HSPI_MISO, HSPI_MOSI, TFT_CS);
#endif

#ifdef USE_ST7798
	tft.init(240, 320, SPI_MODE0);
	tft.invertDisplay(0);
#else
	tft.begin();
#endif
#ifdef BOARD_2432S028R
	pinMode(4, OUTPUT); //LED RED
	digitalWrite(4, 1);
	pinMode(16, OUTPUT); //LED GREEN
	digitalWrite(16, 1);
	pinMode(17, OUTPUT); //LED BLUE
	digitalWrite(17, 1);
#endif
	WiFi.mode(WIFI_STA);
#ifdef ESP32
	WiFi.enableIPv6(); // The API is at times only reachable via IPv6, DBAPI falls back to IPv4 if needed
	WiFi.setSleep(false); // modem sleep misses the router advertisements, IPv6 stops working after a while
#endif
	pinMode(BUT_IN, INPUT_PULLUP);
#ifndef AUTOCONFIG
	WiFi.mode(WIFI_STA);
	WiFi.begin(ssid, password);
#else
#ifdef ESP32
	// The partition is named littlefs in esp32_4M.csv, but spiffs in the default tables of older
	// installations (an update keeps the partition table). Formats if it wasn't used before.
	if (!LittleFS.begin(true, "/littlefs", 10, "littlefs") && !LittleFS.begin(true, "/littlefs", 10, "spiffs")) {
#else
	if (!LittleFS.begin()) {
#endif
		Serial.println("LittleFS mount failed");
	} else {
		readParams();
	}
	wifiManager.setAPCallback(configModeCallback);
	wifiManager.addParameter(&stationNameParameter);
	wifiManager.addParameter(&rotationParameter);
	wifiManager.addParameter(&ldrParameter);
#ifdef SCROLLING_ENABLED
	wifiManager.addParameter(&scrollingParameter);
#endif
	wifiManager.addParameter(&designParameter);
	wifiManager.addParameter(&offsetParameter);
	wifiManager.addParameter(&filterICEParameter);
	wifiManager.addParameter(&filterICECParameter);
	wifiManager.addParameter(&filterIRParameter);
	wifiManager.addParameter(&filterREParameter);
	wifiManager.addParameter(&filterSParameter);
	wifiManager.addParameter(&filterBUSParameter);
	wifiManager.addParameter(&filterSHIPParameter);
	wifiManager.addParameter(&filterUParameter);
	wifiManager.addParameter(&filterSTBParameter);
	wifiManager.addParameter(&filterASTParameter);
#ifdef AUTOUPDATE
	wifiManager.addParameter(&autoUpdateParameter);
#endif
	refreshParameters();
	wifiManager.setSaveConfigCallback(saveConfigCallback);
	wifiManager.setSaveParamsCallback(saveParamsCallback);
	wifiManager.setConnectTimeout(30);
	wifiManager.setConfigPortalTimeout(120);
#endif
	pinMode(TFT_BL, OUTPUT);
	digitalWrite(TFT_BL, HIGH);
	tft.fillScreen(COLOR_BLACK);
	tft.setTextColor(COLOR_WHITE);
	tft.setRotation(rotation);
	tft.setTextSize(2);
#ifdef AUTOUPDATE
	// Release builds show their version, the connection text starts in the second line
	tft.println(AUTOUPDATE_VERSION);
	Serial.println(AUTOUPDATE_VERSION);
#endif
	tft.print("Verbinde...");
 	Serial.print("Verbinde...");
#ifdef AUTOCONFIG
	if (!wifiManager.autoConnect(apSSID, apPassword)) {
		afterConfigCallback(); // try to save either way 
		failedConfig();
	}
	restoreWiFi();
	afterConfigCallback();
#else
	while (WiFi.status() != WL_CONNECTED) {
		tft.write('.');
		Serial.write('.');
		delay(500);
	}
#endif
#ifdef ENABLEOTA
	ArduinoOTA.onStart(updateStarted);
	ArduinoOTA.onEnd([]() {
		updateInhibit = false;
		tft.println("Fertig, starte neu.");
	});
	ArduinoOTA.onError([](ota_error_t e) {
		updateInhibit = false;
		tft.println("Fehler.");
		delay(5000);
		drawStaticContent();
	});
	ArduinoOTA.setPassword(otaPassword);
	ArduinoOTA.begin();
#endif
#ifdef ESP32
	analogSetAttenuation(ADC_2_5db); // ESP8266 equivalent 1.1V max
#endif
	db.setAGFXOutput(true);
	Serial.println();
	// Retry if no data available
	for (uint8_t i = 0; i < 3 && fromStation == NULL; i++) {
		fromStation = db.getStation(fromStationName);
	}
	if (fromStation == NULL) {
		strncpy(errorMessage, "Station konnte nicht\nabgerufen werden.", sizeof(errorMessage));
		// No changes made, connection issue? Try to restart.
		if (doReconfig()) {
			ESP.restart();
		}
	}
	yield();
	timeClient.begin();
	timeClient.setTimeOffset(3600); // CET
	adjustTime(3600);
	setSyncProvider(getNtpTime);
	drawStaticContent();
}

void loop() {
	if (nextTime < millis() && !updateInhibit) {
		timeClient.update();
		time_t tnow = timeClient.getEpochTime();
		tdst = dst(tnow);
		if (old_time / 60 != tdst / 60) {
			drawTime();
		}
		nextTime = millis() + 1000;
	}
	if (nextCheck < millis() && !updateInhibit) {
		if (WiFi.status() != WL_CONNECTED) {
			Serial.println("Disconnected");
			failedConnection++;
		} else {
			failedConnection = 0;
		}
		// Try to refetch station
		if (fromStation == NULL) {
			fromStation = db.getStation(fromStationName);
		}
		// Reconfigure if station is still unknown
		if (fromStation == NULL) {
			strncpy(errorMessage, "Station konnte nicht\nabgerufen werden.", sizeof(errorMessage));
			// No changes made, connection issue? Try to restart.
			if (doReconfig()) {
				ESP.restart();
			}
		}
		// Still unknown (e.g. configuration portal timed out), try again later instead of dereferencing NULL
		if (fromStation == NULL) {
			nextCheck = millis() + 10000;
			return;
		}
		Serial.println("Reload");
		da = db.getDepartures(fromStation->stationId, NULL, tdst + timeOffset * 60L, activeDesign->maxEntries, 3, filter);
		Serial.println(db.getError());
		departure = da;
		if (departure != NULL) {
			failedConnection = 0; // Reset, as we got a result anyways.
			failedUpdates = 0;
		} else {
			failedUpdates++;
			Serial.print("Update failed, currently at ");
			Serial.println(failedUpdates);
		}
		uint16_t pos = activeDesign->headerOffset;
		while (departure != NULL) {
			if (!drawDeparture(departure, pos)) break;
			departure = departure->next;
		}
		tft.setTextColor(COLOR_RED);
		// clear empty spots (not enough departures) only if the request succeeded.
		while (pos + activeDesign->itemHeight - 2 <= tft.height() && db.getError() == DBERR_NONE) {
			tft.fillRect(0, pos - 1, tft.width(), 18, activeDesign->backgroundColor);
			pos += activeDesign->itemHeight;
		}
		if (failedConnection == 5) {
			tft.fillScreen(COLOR_RED);
			tft.setTextColor(COLOR_WHITE);
			tft.setFont();
			tft.setTextSize(2);
			tft.setCursor(0, 0);
			tft.println("WLAN Verbindung fehl\n-geschlagen");
			tft.print("Starte neu...");
			delay(5000);
			ESP.restart();
		}
		nextCheck = millis() + 50000;
	}
	if (scrollingEnabled && activeDesign->canScroll && nextScroll < millis() && !updateInhibit && da != NULL) {
		departure = da;
		uint16_t pos = activeDesign->headerOffset;
		while (departure != NULL && pos + activeDesign->itemHeight - 2 < tft.height()) {
			printScroll(departure->target, pos, false, departure->cancelled, departure->special);
			pos += activeDesign->itemHeight;
			departure = departure->next;
		}
		scroll++;
		nextScroll = millis() + SCROLL_INTERVAL;
	}
#ifdef AUTOUPDATE
	if (autoUpdateEnabled && !updateInhibit && (int32_t)(millis() - nextUpdateCheck) >= 0 && WiFi.status() == WL_CONNECTED) {
		// A day, or an hour if the latest release could not be determined
		nextUpdateCheck = millis() + (checkForUpdate() ? 24UL * 3600 * 1000 : 3600UL * 1000);
	}
#endif
#ifdef ENABLEOTA
	ArduinoOTA.handle();
#endif
#ifdef AUTOCONFIG
	checkConfigRequest();
#endif
	if (ldr_pin > 0) { //0 is never an analog in
		if (nextBrightness < millis()) {
			uint16_t b = analogRead(ldr_pin);
#ifdef ESP32
			b >>= 2;
#endif
			if (b < currentBrightness) {
				currentBrightness--;
			} else if (b > currentBrightness) {
				currentBrightness++;
			}
			uint16_t brightness = map(currentBrightness, 1023, 0, MIN_BRIGHTNESS, MAX_BRIGHTNESS);
			analogWrite(TFT_BL, brightness);
#ifdef DEBUG_BRIGHTNESS
			Serial.print("B:\t");
			Serial.print(b);
			Serial.print("\tCB:\t");
			Serial.print(currentBrightness);
			Serial.print("\tL:\t");
			Serial.println(brightness);
#endif
			nextBrightness = millis() + 10;
		}
	}
}

time_t dst(time_t t) {
	if (month(t) > 3 && month(t) < 10) { //Apr-Sep
		return t + 3600;
	} else if (month(t) == 3 && day(t) - weekday(t) >= 24) { //Date at or after last sunday in March
		if (weekday(t) == 1) { //Sunday to switch to dst
			if (hour(t) >= 2) { //Time after 2AM
				return t + 3600;
			}
		} else { //Date after last sunday in March
			return t + 3600;
		}
	} else if (month(t) == 10 && day(t) - weekday(t) < 24) { //Date before last sunday in October
		return t + 3600;
	} else if (month(t) == 10 && day(t) - weekday(t) >= 24) { //Date at or after last sunday in March
		if (weekday(t) == 1) { //Sunday to switch back from dst
			if (hour(t) < 3) { //Time before 2AM without DST (3AM DST, which doesn't exist)
				return t + 3600;
			}
		}
	}
	return t;
}
