//
// zxvpi.cpp -- la máquina (núcleo de ../core) en la Raspberry Pi 3B, sobre
// Circle (AArch64): CPU con el JIT, imagen 640x480 RGB565 por HDMI, sonido a
// 48 kHz por HDMI (o por el jack con sounddev=sndpwm en cmdline.txt) y
// teclado USB con la distribución española.
//
// Sin la ROM oficial todavía: arranca el programa de prueba (guest/demo.c).
//
#include <circle/actled.h>
#include <circle/koptions.h>
#include <circle/devicenameservice.h>
#include <circle/cputhrottle.h>
#include <circle/serial.h>
#include <circle/exceptionhandler.h>
#include <circle/interrupt.h>
#include <circle/timer.h>
#include <circle/logger.h>
#include <circle/bcmframebuffer.h>
#include <circle/bcmpropertytags.h>
#include <circle/machineinfo.h>
#include <circle/stdarg.h>
#include <circle/usb/usbhcidevice.h>
#include <circle/usb/usbkeyboard.h>
#include <circle/usb/usbgamepad.h>
#include <circle/sound/hdmisoundbasedevice.h>
#include <circle/sound/pwmsoundbasedevice.h>
#include <circle/startup.h>
#include <circle/sched/scheduler.h>
#include <circle/sched/task.h>
#include <circle/net/netsubsystem.h>
#include <circle/net/dnsclient.h>
#include <circle/net/ntpclient.h>
#include <circle/net/ipaddress.h>
#include <circle/string.h>
#include <circle/util.h>
#include <circle/new.h>
#include <circle/types.h>
#include <SDCard/emmc.h>
#include <wlan/bcm4343.h>
#include <wlan/hostap/wpa_supplicant/wpasupplicant.h>
#include <fatfs/ff.h>
#include "fs_fatfs.h"

extern "C" {
#include "zxv_machine.h"
#include "zxv_keymap.h"
#include "zxv_joy.h"
#include "jit_a64.h"
#include "demo_bin.h"
#include "fstest_bin.h"
#include <circle/chargenerator.h>
#ifndef ZXV_RUN
#define ZXV_RUN jit_run
#endif

void *rv_host_alloc (size_t n)
{
	u8 *p = new u8[n];
	if (p) memset (p, 0, n);
	return p;
}

void rv_host_free (void *p)
{
	delete [] (u8 *) p;
}
}

static const char FromKernel[] = "zxvpi";

enum TShutdownMode { ShutdownNone, ShutdownHalt, ShutdownReboot };

static boolean HasKey (const u8 *p, u8 k)
{
	for (unsigned i = 0; i < 6; i++) if (p[i] == k) return TRUE;
	return FALSE;
}
static CSerialDevice *s_pSerial;

// --- Teclado: informes del USB (en la interrupción) a una cola -----------

struct TKeyReport { u8 Mods; u8 Keys[6]; };
static TKeyReport s_Reports[64];
static volatile unsigned s_nRepHead, s_nRepTail;

static void KeyStatusRaw (unsigned char ucModifiers, const unsigned char RawKeys[6])
{
	unsigned h = s_nRepHead;
	if (h - s_nRepTail >= 64) return;
	s_Reports[h & 63].Mods = ucModifiers;
	memcpy (s_Reports[h & 63].Keys, RawKeys, 6);
	s_nRepHead = h + 1;
}

static volatile boolean s_bKeyboardGone;
static void KeyboardRemoved (CDevice *pDevice, void *pContext)
{
	s_bKeyboardGone = TRUE;
}

static unsigned s_nRunLog;
static int RunLogged (rv_cpu *c, int32_t budget)
{
	uint32_t pc0 = rv_get_pc (c);
	u64 i0 = c->instret;
	int r = ZXV_RUN (c, budget);
	if (s_nRunLog < 60)
	{
		s_nRunLog++;
		CLogger::Get ()->Write (FromKernel, LogDebug, "run %d: pc %08X -> %08X, r %d, instr %u",
					budget, pc0, rv_get_pc (c), r, (unsigned) (c->instret - i0));
	}
	return r;
}

// Servicios de los programas de prueba: 0 salir, 1 escribir un carácter
static char s_Line[160];
static unsigned s_nLine;
static int Service (void *u, rv_cpu *c, int n)
{
	if (n == 1)
	{
		char ch = (char) c->x[10];
		if (ch == '\n' || s_nLine == sizeof s_Line - 1)
		{
			s_Line[s_nLine] = 0;
			CLogger::Get ()->Write (FromKernel, LogNotice, "%s", s_Line);
			s_nLine = 0;
		}
		else s_Line[s_nLine++] = ch;
		return 0;
	}
	if (n == 0)
	{
		CLogger::Get ()->Write (FromKernel, LogNotice, "el programa ha terminado: %d", (int) c->x[10]);
		return 1;
	}
	return 1;
}

// El reloj: la Pi no tiene. CTimer lleva la hora UTC. La pone el usuario
// (clock_set, en hora local) o un servidor NTP por la red. Sin ninguna de
// las dos, ZXV_E_NOCLOCK y los ficheros se fechan el 1-1-2026 (spec §7.9).
// Hora local = UTC + zxvtz minutos (60 por omisión, la España peninsular)
// y una hora más en verano con la regla europea (zxvdst=0 la quita).
static volatile boolean s_bClockSet;
static int s_nTZMinutes = 60;
static boolean s_bEUDST = TRUE;

static unsigned DaysFrom1970 (unsigned y, unsigned m, unsigned d)
{
	static const unsigned cum[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
	unsigned days = (y - 1970) * 365 + (y - 1969) / 4 + cum[m - 1] + d - 1;
	if (m > 2 && y % 4 == 0) days++;
	return days;
}

// El último domingo de un mes, a la 01:00 UTC
static unsigned LastSundayUTC (unsigned y, unsigned m, unsigned mdays)
{
	unsigned d = DaysFrom1970 (y, m, mdays);
	unsigned wd = (d + 4) % 7;                       // 0 domingo (1-1-1970, jueves)
	return (d - wd) * 86400 + 3600;
}

static unsigned YearOf (unsigned t)
{
	unsigned y = 1970, days = t / 86400;
	for (;;)
	{
		unsigned len = y % 4 == 0 ? 366 : 365;
		if (days < len) return y;
		days -= len; y++;
	}
}

static int LocalOffset (unsigned utc)
{
	int off = s_nTZMinutes * 60;
	if (s_bEUDST)
	{
		unsigned y = YearOf (utc);
		if (utc >= LastSundayUTC (y, 3, 31) && utc < LastSundayUTC (y, 10, 31))
			off += 3600;
	}
	return off;
}

// La zona de CTimer (la usa FatFs para fechar) al día: en Circle, SetTimeZone
// cambia la lectura UTC y deja la local, así que se vuelve a poner la UTC.
static void ApplyTimeZone (void)
{
	static int nCurrent = 0;
	CTimer *pTimer = CTimer::Get ();
	unsigned utc = pTimer->GetUniversalTime ();
	int nWant = LocalOffset (utc) / 60;
	if (nWant == nCurrent) return;
	pTimer->SetTimeZone (nWant);
	nCurrent = nWant;
	pTimer->SetTime (utc, FALSE);
}

// La frecuencia real del ARM (MHz) y el estado de subtensión del firmware
// (el rayo en pantalla: con él el firmware baja el ARM a 600 MHz y la
// máquina no llega a tiempo real).
static unsigned ArmMHz (void)
{
	CBcmPropertyTags Tags;
	TPropertyTagClockRate r;
	r.nClockId = CLOCK_ID_ARM;
	r.nRate = 0;
	if (!Tags.GetTag (PROPTAG_GET_CLOCK_RATE_MEASURED, &r, sizeof r, 4)) return 0;
	return r.nRate / 1000000;
}

// La fuente no da bastante ahora mismo (no "hubo"): entonces no se escribe
// en la tarjeta lo que puede esperar (el registro y las preferencias), porque
// una caída de tensión a mitad de una escritura la puede dejar dañada
static boolean UnderVoltageNow (void)
{
	CBcmPropertyTags Tags;
	TPropertyTagSimple t;
	t.nValue = 0;
	if (!Tags.GetTag (PROPTAG_GET_THROTTLED, &t, sizeof t, 4)) return FALSE;
	return (t.nValue & 0x1) != 0;
}

static const char *PowerState (void)
{
	CBcmPropertyTags Tags;
	TPropertyTagSimple t;
	t.nValue = 0;
	if (!Tags.GetTag (PROPTAG_GET_THROTTLED, &t, sizeof t, 4)) return "";
	if (t.nValue & 0x1) return ", SUBTENSION (fuente floja)";
	if (t.nValue & 0x4) return ", LIMITADA POR TEMPERATURA";
	if (t.nValue & 0x10000) return ", hubo subtension";
	if (t.nValue & 0x40000) return ", hubo limitacion";
	return "";
}

static int ClockGet (void *u, uint8_t c[8])
{
	if (!s_bClockSet) return -16;
	unsigned utc = CTimer::Get ()->GetUniversalTime ();
	// Los programas lo leen sin parar esperando el cambio de segundo
	// (ZXV-BENCH): mientras no cambie el segundo, lo de la vez anterior.
	static unsigned s_nLast = 0;
	static uint8_t s_Last[8];
	if (utc == s_nLast && s_nLast) { memcpy (c, s_Last, 8); return 0; }
	unsigned t = (unsigned) ((int) utc + LocalOffset (utc));
	unsigned sec = t % 60, min = t / 60 % 60, hour = t / 3600 % 24, days = t / 86400;
	unsigned y = 1970;
	for (;;)
	{
		unsigned len = y % 4 == 0 ? 366 : 365;
		if (days < len) break;
		days -= len; y++;
	}
	static const unsigned ml[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	unsigned m = 0;
	for (;;)
	{
		unsigned len = ml[m] + (m == 1 && y % 4 == 0);
		if (days < len) break;
		days -= len; m++;
	}
	unsigned wd = (t / 86400 + 3) % 7 + 1;          // 1 lunes ... 7 domingo
	c[0] = (uint8_t) y; c[1] = (uint8_t) (y >> 8); c[2] = (uint8_t) (m + 1); c[3] = (uint8_t) (days + 1);
	c[4] = (uint8_t) hour; c[5] = (uint8_t) min; c[6] = (uint8_t) sec; c[7] = (uint8_t) wd;
	memcpy (s_Last, c, 8); s_nLast = utc;
	return 0;
}

static int ClockSet (void *u, const uint8_t c[8])
{
	unsigned y = c[0] | c[1] << 8;
	unsigned t = DaysFrom1970 (y, c[2], c[3]) * 86400 + c[4] * 3600 + c[5] * 60 + c[6];
	unsigned utc = (unsigned) ((int) t - LocalOffset ((unsigned) ((int) t - s_nTZMinutes * 60)));
	CTimer::Get ()->SetTime (utc, FALSE);
	s_bClockSet = TRUE;
	ApplyTimeZone ();
	return 0;
}

// Las preferencias de la máquina (idioma, clic de las teclas, menú de
// arranque...) se quedan al apagar: en SD:/zxvprefs.txt, fuera de la vista
// de la máquina. La ROM avisa al cambiarlas; se escriben en el bucle
// principal, no dentro del servicio.
#define PREFS_FILE "SD:/zxvprefs.txt"
static volatile u32 s_nPrefs, s_nLang;
static volatile boolean s_bPrefsDirty;

static void PrefsChanged (void *u, uint32_t prefs, uint32_t lang)
{
	s_nPrefs = prefs;
	s_nLang = lang;
	s_bPrefsDirty = TRUE;
}

static u32 PrefsValue (const char *pText, const char *pKey, u32 nDefault)
{
	const char *p = strstr (pText, pKey);
	if (!p) return nDefault;
	p += strlen (pKey);
	if (*p < '0' || *p > '9') return nDefault;
	u32 v = 0;
	while (*p >= '0' && *p <= '9') v = v * 10 + (u32) (*p++ - '0');
	return v;
}

static boolean LoadPrefs (u32 *pPrefs, u32 *pLang)
{
	FIL f;
	if (f_open (&f, PREFS_FILE, FA_READ | FA_OPEN_EXISTING) != FR_OK) return FALSE;
	char Buf[128];
	UINT n = 0;
	FRESULT r = f_read (&f, Buf, sizeof Buf - 1, &n);
	f_close (&f);
	if (r != FR_OK) return FALSE;
	Buf[n] = 0;
	*pPrefs = PrefsValue (Buf, "prefs=", *pPrefs);
	*pLang = PrefsValue (Buf, "lang=", *pLang);
	return TRUE;
}

static void SavePrefs (void)
{
	s_bPrefsDirty = FALSE;
	CString s;
	s.Format ("prefs=%u\nlang=%u\n", (unsigned) s_nPrefs, (unsigned) s_nLang);
	FIL f;
	if (f_open (&f, PREFS_FILE, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return;
	UINT w;
	f_write (&f, (const char *) s, s.GetLength (), &w);
	f_close (&f);
}

// La hora por la red: espera a la dirección (DHCP), pide la hora a un
// servidor NTP y la vuelve a pedir cada hora. Si falla, vuelve a probar a
// los 30 s, luego a los 60, 120... hasta una hora (sin red no se llena el
// registro); el fallo se anota solo la primera vez de cada racha.
class CClockTask : public CTask
{
public:
	CClockTask (CNetSubSystem *pNet, const char *pServer)
	:	m_pNet (pNet), m_Server (pServer) { SetName ("hora"); }

	void Run (void)
	{
		CScheduler *pSched = CScheduler::Get ();
		while (!m_pNet->IsRunning ()) pSched->Sleep (1);
		CString IP;
		m_pNet->GetConfig ()->GetIPAddress ()->Format (&IP);
		CLogger::Get ()->Write ("hora", LogNotice, "red lista (%s); pido la hora a %s",
					(const char *) IP, (const char *) m_Server);
		unsigned nFails = 0;
		for (;;)
		{
			unsigned nWait = 30;
			const char *pError = 0;
			CIPAddress IP;
			CDNSClient DNS (m_pNet);
			if (DNS.Resolve (m_Server, &IP))
			{
				CNTPClient NTP (m_pNet);
				unsigned t = NTP.GetTime (IP);
				if (t != 0 && CTimer::Get ()->SetTime (t, FALSE))
				{
					if (!s_bClockSet)
						CLogger::Get ()->Write ("hora", LogNotice, "en hora por NTP");
					else if (nFails)
						CLogger::Get ()->Write ("hora", LogNotice, "NTP vuelve a contestar");
					s_bClockSet = TRUE;
					ApplyTimeZone ();
					nWait = 3600;
					nFails = 0;
				}
				else
					pError = "%s no contesta";
			}
			else
				pError = "no encuentro %s (DNS)";
			if (pError)
			{
				if (!nFails)
					CLogger::Get ()->Write ("hora", LogWarning, pError, (const char *) m_Server);
				if (nFails < 7) nFails++;
				nWait = 30u << (nFails - 1);            // 30 s ... 32 min
				if (nWait > 3600) nWait = 3600;
			}
			pSched->Sleep (nWait);
		}
	}

private:
	CNetSubSystem *m_pNet;
	CString m_Server;
};

// La red WiFi de SD:/wpa_supplicant.conf: el primer "ssid=" (entre comillas
// o tal cual); "TU_RED" es el ejemplo sin rellenar.
#define WLAN_FIRMWARE	"SD:/firmware/"
#define WLAN_CONFIG	"SD:/wpa_supplicant.conf"
#define WLAN_UNSET_SSID	"TU_RED"

static boolean ReadSSID (const char *pFile, char *pSSID, unsigned nSize)
{
	FIL File;
	if (f_open (&File, pFile, FA_READ | FA_OPEN_EXISTING) != FR_OK) return FALSE;
	static char Buffer[4096];
	UINT nRead = 0;
	FRESULT Result = f_read (&File, Buffer, sizeof Buffer - 1, &nRead);
	f_close (&File);
	if (Result != FR_OK) return FALSE;
	Buffer[nRead] = '\0';
	for (char *p = Buffer; (p = strstr (p, "ssid=")) != 0; p += 5)
	{
		if (p > Buffer && p[-1] != ' ' && p[-1] != '\t' && p[-1] != '\n' && p[-1] != '{')
			continue;                                // bssid=, scan_ssid=
		const char *pLine = p;
		while (pLine > Buffer && pLine[-1] != '\n') pLine--;
		while (*pLine == ' ' || *pLine == '\t') pLine++;
		if (*pLine == '#') continue;
		const char *pValue = p + 5;
		char cEnd = '\n';
		if (*pValue == '"') { pValue++; cEnd = '"'; }
		unsigned n = 0;
		while (   pValue[n] != '\0' && pValue[n] != cEnd && pValue[n] != '\r'
		       && (cEnd == '"' || (pValue[n] != ' ' && pValue[n] != '\t' && pValue[n] != '}'))
		       && n < nSize - 1)
		{
			pSSID[n] = pValue[n];
			n++;
		}
		pSSID[n] = '\0';
		return n > 0;
	}
	return FALSE;
}

// --- El Wi-Fi para la ROM (interfaz v7, spec §7.13) -----------------------
// El cuadro Wi-Fi del menú EDIT: estado, buscar redes, unirse y salir, sobre
// el wpa_supplicant de Circle (funciones zxv_wpa_* en su main_circle.cpp).
// La red elegida se guarda en SD:/wpa_supplicant.conf. Emparejar PC (la carga
// por la red de zxv-link) no está.
struct zxv_wpa_net { char ssid[33]; signed char level; unsigned char lock, channel; };
extern "C++" {
int  zxv_wpa_status (char *pSSID, int *pLevel, int *pScanning);
void zxv_wpa_scan (void);
int  zxv_wpa_list (zxv_wpa_net *pOut, int nMax);
int  zxv_wpa_join (const char *pSSID, const char *pPSK);
void zxv_wpa_off (void);
}

static CNetSubSystem *s_pWiFiNet;
static char s_WiFiName[16] = "ZX-V";
static unsigned s_nScanTicks;        // cuándo se pidió la búsqueda (0: no)

// SD:/wpa_supplicant.conf con la red (o sin ninguna), conservando country=
static void WriteWLANConfig (const char *pSSID, const char *pPSK)
{
	char Country[3] = "ES";
	FIL f;
	if (f_open (&f, WLAN_CONFIG, FA_READ | FA_OPEN_EXISTING) == FR_OK)
	{
		static char Buf[4096];
		UINT n = 0;
		if (f_read (&f, Buf, sizeof Buf - 1, &n) == FR_OK)
		{
			Buf[n] = 0;
			const char *p = strstr (Buf, "country=");
			if (p && p[8] >= 'A' && p[8] <= 'Z' && p[9] >= 'A' && p[9] <= 'Z')
				Country[0] = p[8], Country[1] = p[9];
		}
		f_close (&f);
	}
	CString s;
	s.Format ("# Lo escribe ZXV-Pi desde el cuadro Wi-Fi de la ROM (EDIT > Wi-Fi)\ncountry=%s\n", Country);
	if (pSSID && *pSSID)
	{
		CString Net;
		if (*pPSK)
			Net.Format ("\nnetwork={\n\tssid=\"%s\"\n\tpsk=\"%s\"\n\tscan_ssid=1\n}\n", pSSID, pPSK);
		else
			Net.Format ("\nnetwork={\n\tssid=\"%s\"\n\tkey_mgmt=NONE\n\tscan_ssid=1\n}\n", pSSID);
		s.Append (Net);
	}
	if (f_open (&f, WLAN_CONFIG, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return;
	UINT w;
	f_write (&f, (const char *) s, s.GetLength (), &w);
	f_close (&f);
}

static int WiFi (void *u, int op, uint8_t *b, uint32_t len)
{
	switch (op)
	{
	case 0: {                                        // INFO
		char SSID[33];
		int nLevel, bScanning;
		int nState = zxv_wpa_status (SSID, &nLevel, &bScanning);
		if (nState == 0) nState = 6;             // no hay wpa_supplicant: "no conecta"
		if (nState == 3 && !(s_pWiFiNet && s_pWiFiNet->IsRunning ()))
			nState = 2;                      // asociada, esperando la IP
		if (s_nScanTicks)
		{
			unsigned t = CTimer::Get ()->GetClockTicks () - s_nScanTicks;
			if (t < 1500000 || (bScanning && t < 15000000))
				bScanning = 1;
			else
				bScanning = 0, s_nScanTicks = 0;
		}
		else
			bScanning = 0;
		memset (b, 0, 96);
		b[0] = (uint8_t) nState;
		b[1] = (uint8_t) bScanning;
		b[2] = (uint8_t) (int8_t) nLevel;
		strncpy ((char *) b + 12, SSID, 32);
		if (nState == 3)
		{
			CString IP;
			s_pWiFiNet->GetConfig ()->GetIPAddress ()->Format (&IP);
			strncpy ((char *) b + 45, IP, 15);
		}
		strncpy ((char *) b + 61, s_WiFiName, 16);
		return 0;
	}
	case 1:                                          // SCAN
		zxv_wpa_scan ();
		s_nScanTicks = CTimer::Get ()->GetClockTicks () | 1;
		return 0;
	case 2: {                                        // LIST: 10 de 36 bytes
		zxv_wpa_net Nets[10];
		int n = zxv_wpa_list (Nets, 10);
		memset (b, 0, 360);
		for (int i = 0; i < n; i++)
		{
			memcpy (b + 36 * i, Nets[i].ssid, 33);
			b[36 * i + 33] = (uint8_t) Nets[i].level;
			b[36 * i + 34] = Nets[i].lock;
			b[36 * i + 35] = Nets[i].channel;
		}
		return n;
	}
	case 3: {                                        // JOIN: red\0contraseña\0
		const char *pSSID = (const char *) b;
		size_t n = strnlen (pSSID, len);
		if (n == 0 || n > 32 || n + 1 >= len) return -17;
		const char *pPSK = pSSID + n + 1;
		size_t k = strnlen (pPSK, len - n - 1);
		if (k == len - n - 1 || (k != 0 && (k < 8 || k > 63))) return -17;
		if (zxv_wpa_join (pSSID, pPSK) < 0) return -17;
		WriteWLANConfig (pSSID, pPSK);
		CLogger::Get ()->Write (FromKernel, LogNotice, "WiFi: la ROM elige la red \"%s\"", pSSID);
		return 0;
	}
	case 4:                                          // OFF
		zxv_wpa_off ();
		WriteWLANConfig (0, 0);
		CLogger::Get ()->Write (FromKernel, LogNotice, "WiFi: la ROM olvida la red");
		return 0;
	case 6:                                          // FORGET: no hay PC
		return 0;
	}
	return -9;                                       // PAIR: no está
}

// --- Mandos: upad1..upad4 -> JOY0..JOY3 (spec §6.3) ----------------------
// Circle da a cada mando el primer número libre, así que el que se conecta
// tras quitar uno ocupa su hueco, como pide la especificación.

#define MAX_PADS 4
static CUSBGamePadDevice *s_pPad[MAX_PADS];
static boolean s_bPadKnown[MAX_PADS];
static volatile u16 s_PadBits[MAX_PADS];
static volatile boolean s_bPadGone[MAX_PADS];

static void PadStatus (unsigned nIndex, const TGamePadState *p)
{
	if (nIndex >= MAX_PADS) return;
	u16 j = ZXV_JOY_CONN;
	if (s_bPadKnown[nIndex])
	{
		unsigned b = p->buttons;
		if (b & GamePadButtonA) j |= ZXV_JOY_FIRE1;
		if (b & GamePadButtonB) j |= ZXV_JOY_FIRE2;
		if (b & GamePadButtonX) j |= ZXV_JOY_FIRE3;
		if (b & GamePadButtonY) j |= ZXV_JOY_FIRE4;
		if (b & GamePadButtonLB) j |= ZXV_JOY_L;
		if (b & GamePadButtonRB) j |= ZXV_JOY_R;
		if (b & GamePadButtonSelect) j |= ZXV_JOY_SELECT;
		if (b & (GamePadButtonStart | GamePadButtonPlus)) j |= ZXV_JOY_START;
		if (b & GamePadButtonUp) j |= ZXV_JOY_UP;
		if (b & GamePadButtonDown) j |= ZXV_JOY_DOWN;
		if (b & GamePadButtonLeft) j |= ZXV_JOY_LEFT;
		if (b & GamePadButtonRight) j |= ZXV_JOY_RIGHT;
	}
	else
	{
		j |= zxv_joy_generic_buttons (p->buttons);
		if (p->nhats > 0) j |= zxv_joy_hat (p->hats[0]);
	}
	// El stick izquierdo (en los conocidos y en los genéricos, los ejes 0 y 1)
	if (p->naxes >= 2)
	{
		j |= zxv_joy_axis (p->axes[0].value, p->axes[0].minimum, p->axes[0].maximum,
				   ZXV_JOY_LEFT, ZXV_JOY_RIGHT);
		j |= zxv_joy_axis (p->axes[1].value, p->axes[1].minimum, p->axes[1].maximum,
				   ZXV_JOY_UP, ZXV_JOY_DOWN);
	}
	s_PadBits[nIndex] = j;
}

static void PadRemoved (CDevice *pDevice, void *pContext)
{
	for (unsigned i = 0; i < MAX_PADS; i++)
		if (s_pPad[i] == pDevice) { s_pPad[i] = 0; s_bPadGone[i] = TRUE; }
}

// Un fichero de la tarjeta a la flash de la máquina (la ROM, el disco ROM)
static int LoadFlashFile (zxv_machine *m, const char *pPath, u32 nAddr, u32 nMax)
{
	FIL f;
	if (f_open (&f, pPath, FA_READ) != FR_OK) return -1;
	u32 nSize = (u32) f_size (&f);
	if (nSize > nMax) nSize = nMax;
	u8 *pBuf = new u8[nSize];
	UINT got = 0;
	int r = -1;
	if (pBuf && f_read (&f, pBuf, nSize, &got) == FR_OK && got == nSize)
		r = zxv_load_flash (m, nAddr, pBuf, nSize) == 0 ? (int) nSize : -1;
	delete [] pBuf;
	f_close (&f);
	return r;
}

static void Fault (void *u, uint32_t cause, uint32_t tval, uint32_t pc)
{
	CLogger::Get ()->Write (FromKernel, LogError, "fallo de la CPU: causa %u, tval %08X, pc %08X",
				cause, tval, pc);
}

class CKernel
{
public:
	CKernel (void)
	:	m_CPUThrottle (CPUSpeedMaximum),
		m_Timer (&m_Interrupt),
		m_Logger (m_Options.GetLogLevel (), &m_Timer),
		m_USBHCI (&m_Interrupt, &m_Timer, TRUE),
		m_EMMC (&m_Interrupt, &m_Timer, &m_ActLED),
		m_pFrameBuffer (0),
		m_pSound (0),
		m_pKeyboard (0)
	{
		m_ActLED.Blink (3);
	}

	boolean Initialize (void)
	{
		if (!m_Serial.Initialize (115200)) return FALSE;
		s_pSerial = &m_Serial;
		if (!m_Logger.Initialize (&m_Serial)) return FALSE;
		if (!m_Interrupt.Initialize ()) return FALSE;
		if (!m_Timer.Initialize ()) return FALSE;

		// La tarjeta lo primero: así zxvpi.txt cuenta hasta dónde llega el
		// arranque aunque la pantalla o el USB fallen (cada paso se guarda)
		m_Timer.SetTime (DaysFrom1970 (2026, 1, 1) * 86400, TRUE);
		boolean bCard = m_EMMC.Initialize () && f_mount (&m_FileSystem, "SD:", 1) == FR_OK;
		m_bCard = bCard;
		Step ("arranque: %s, %s", CMachineInfo::Get ()->GetMachineName (), bCard ? "tarjeta montada" : "SIN tarjeta");

		// La pantalla: 640x480 a 16 bits con dos páginas; si no, con una
		m_pFrameBuffer = new CBcmFrameBuffer (ZXV_OUT_W, ZXV_OUT_H, 16, ZXV_OUT_W, ZXV_OUT_H * 2);
		if (m_pFrameBuffer->Initialize ())
			m_nPages = 2;
		else
		{
			Step ("pantalla: sin doble pagina, pruebo con una");
			delete m_pFrameBuffer;
			m_pFrameBuffer = new CBcmFrameBuffer (ZXV_OUT_W, ZXV_OUT_H, 16, ZXV_OUT_W, ZXV_OUT_H);
			if (!m_pFrameBuffer->Initialize ())
			{
				Step ("pantalla: el firmware no da 640x480 a 16 bits; paro");
				return FALSE;
			}
			m_nPages = 1;
		}
		Step ("pantalla lista: %ux%u, %u bits, pitch %u, %u pagina(s)", m_pFrameBuffer->GetWidth (),
		      m_pFrameBuffer->GetHeight (), m_pFrameBuffer->GetDepth (), m_pFrameBuffer->GetPitch (), m_nPages);

#ifndef ZXV_NOUSB	// solo para probar en QEMU raspi4b, que no emula el PCIe (el USB) de la Pi 4
		if (!m_USBHCI.Initialize ())
		{
			Step ("USB: no arranca; paro");
			return FALSE;
		}
		Step ("USB listo");
#endif

		// La tarjeta de la máquina: la carpeta zxv/ de la SD
		if (bCard)
			m_pSD = fs_fatfs_init ("SD:/zxv");
		if (!m_pSD) m_Logger.Write (FromKernel, LogWarning, "sin tarjeta para la maquina");

		// El sonido antes que la red (la WLAN se lleva interrupciones y tiempo)
		const char *pSnd = m_Options.GetSoundDevice ();
		if (strcmp (pSnd, "sndpwm") == 0)
			m_pSound = new CPWMSoundBaseDevice (&m_Interrupt, 48000, 2048);
		else
			m_pSound = new CHDMISoundBaseDevice (&m_Interrupt, 48000, 384 * 4);
		if (m_pSound)
		{
			m_pSound->SetWriteFormat (SoundFormatSigned16, 2);
			if (!m_pSound->AllocateQueue (100) || !m_pSound->Start ())
			{
				m_Logger.Write (FromKernel, LogWarning, "sin sonido");
				delete m_pSound;
				m_pSound = 0;
			}
			else
				m_Logger.Write (FromKernel, LogNotice, "sonido por %s a 48 kHz",
						strcmp (pSnd, "sndpwm") == 0 ? "el jack" : "HDMI");
		}

		// La hora por la red (WiFi o cable), con la tarjeta ya montada; no espera
		s_nTZMinutes = (int) m_Options.GetAppOptionDecimal ("zxvtz", 60);
		s_bEUDST = m_Options.GetAppOptionDecimal ("zxvdst", 1) != 0;
		StartNetwork ();

		return TRUE;
	}

	TShutdownMode Run (void)
	{
		zxv_host h;
		memset (&h, 0, sizeof h);
		h.fault = Fault;
		h.service = Service;
		h.clock_get = ClockGet;
		h.clock_set = ClockSet;
		h.prefs_changed = PrefsChanged;
		if (m_pWPA) h.wifi = WiFi;              // interfaz v7: el cuadro Wi-Fi
		h.sd = m_pSD;
		h.inval = jit_invalidate_range;
		h.run = ZXV_RUN;
		m_pMachine = new zxv_machine;
		if (!m_pMachine || zxv_init (m_pMachine, &h) || jit_init (&m_pMachine->cpu))
		{
			m_Logger.Write (FromKernel, LogPanic, "sin memoria para la máquina");
			return ShutdownHalt;
		}
		m_pMachine->host.flush = jit_flush;
		{
			u32 nPrefs = m_pMachine->prefs, nLang = m_pMachine->lang;
			if (LoadPrefs (&nPrefs, &nLang))
			{
				m_pMachine->prefs = nPrefs;
				m_pMachine->lang = nLang;
				m_Logger.Write (FromKernel, LogNotice, "preferencias: %u, idioma %c%c",
						nPrefs, (char) (nLang & 0xFF), (char) (nLang >> 8));
			}
		}
		zxv_keyboard (m_pMachine, 0);           // KBD_INFO: sin teclado hasta que el USB reconozca uno
		zxv_power_on (m_pMachine);
		// rom.bin en la raíz de la tarjeta: la ROM de ZX-V (sin cambios); si no
		// está, el programa de prueba.
		const char *pProg = m_Options.GetAppOptionString ("zxvprog", "rom");
		int nRom = strcmp (pProg, "rom") == 0
			 ? LoadFlashFile (m_pMachine, "SD:/rom.bin", 0x10040000u, 0x80000u) : -1;
		if (nRom > 0)
		{
			int nDisk = LoadFlashFile (m_pMachine, "SD:/romdisk.bin", 0x10400000u, 0x27B000u);
			m_Logger.Write (FromKernel, LogNotice, "ROM: %d bytes, disco ROM: %d bytes", nRom, nDisk);
			zxv_start (m_pMachine, 0x10040000u);
			pProg = "ROM de ZX-V";
		}
		else if (strcmp (pProg, "rom") == 0)
		{
			// Sin rom.bin: un aviso en pantalla (la demo de prueba, que salía
			// antes, parecía un fallo). La demo sigue con zxvprog=demo.
			NoRomScreen ();
		}
		else
		{
			if (strcmp (pProg, "fstest") == 0)
				zxv_load_ram (m_pMachine, 0x20034000u, fstest_bin, sizeof fstest_bin);
			else
			{
				zxv_load_ram (m_pMachine, 0x20034000u, demo_bin, sizeof demo_bin);
				pProg = "demo";
			}
			zxv_start (m_pMachine, 0x20034000u);
		}
		m_Logger.Write (FromKernel, LogNotice, "ZXV-Pi: maquina en marcha (%s)", pProg);

		u16 *pFB = (u16 *) (uintptr) m_pFrameBuffer->GetBuffer ();
		unsigned nPitch = m_pFrameBuffer->GetPitch () / 2;
		unsigned nPage = 0;
		u64 nNext = CTimer::GetClockTicks64 ();
		u64 nStatT = nNext, nBusy = 0;
		unsigned nFrames = 0, nTotal = 0;

		for (;;)
		{
			PollKeyboard ();

			u64 t0 = CTimer::GetClockTicks64 ();
			if (m_nDebug < 3) m_Logger.Write (FromKernel, LogDebug, "imagen %u: cpu pc %08X", m_nDebug, rv_get_pc (&m_pMachine->cpu));
			zxv_frame (m_pMachine);
			if (m_nDebug < 3) m_Logger.Write (FromKernel, LogDebug, "imagen %u hecha en %u us, instret %u", m_nDebug++,
				(unsigned) (CTimer::GetClockTicks64 () - t0), (unsigned) m_pMachine->cpu.instret);

			// Imagen: a la página oculta y cambio en el siguiente VSYNC
			if (m_nPages == 2) nPage ^= 1;
			u16 *pDst = pFB + nPage * ZXV_OUT_H * nPitch;
			for (unsigned y = 0; y < ZXV_OUT_H; y++)
				memcpy (pDst + y * nPitch, m_pMachine->fb + y * ZXV_OUT_W, ZXV_OUT_W * 2);
			if (m_nPages == 2)
				m_pFrameBuffer->SetVirtualOffset (0, nPage * ZXV_OUT_H);

			// Sonido
			// GetQueueFramesAvail () es lo que hay en la cola esperando a
			// sonar (no el hueco): se escribe si cabe una imagen más
			if (m_pSound && m_pSound->GetQueueSizeFrames () - m_pSound->GetQueueFramesAvail () >= ZXV_SAMPLES)
				m_pSound->Write (m_pMachine->audio, ZXV_SAMPLES * 4);

			u64 tEmu = CTimer::GetClockTicks64 () - t0;
			SlowFrames (tEmu);

			nBusy += CTimer::GetClockTicks64 () - t0;
			if (++nFrames == 300)
			{
				u64 now = CTimer::GetClockTicks64 ();
				// Cada 5 s los 3 primeros minutos; luego, cada minuto
				static unsigned nStatN = 0;
				if (++nStatN <= 36 || nStatN % 12 == 0)
				m_Logger.Write (FromKernel, LogNotice, "%u imagenes en %u ms, ocupado %u %%, %u M ciclos/s;"
						" ARM %u MHz, %u C%s; sonido en cola %d",
						nFrames, (unsigned) ((now - nStatT) / 1000),
						(unsigned) (nBusy * 100 / (now - nStatT)),
						(unsigned) ((m_pMachine->cpu.instret - m_nInstret0) / (now - nStatT)),
						ArmMHz (), m_CPUThrottle.GetTemperature (), PowerState (),
						m_pSound ? (int) m_pSound->GetQueueFramesAvail () : -1);
				m_nInstret0 = m_pMachine->cpu.instret;
				nStatT = now; nBusy = 0; nFrames = 0;
			}

			// El registro a SD:/zxvpi.txt a los 10 s, 30 s, 1 min y 3 min, y
			// luego cada 10 min: cada escritura toca el directorio raíz de la
			// tarjeta, y un apagón a medias lo puede dejar dañado (el registro
			// de Circle guarda 16 KB, de sobra para 10 min)
			++nTotal;
			if (nTotal == 600 || nTotal == 1800 || nTotal == 3600 || nTotal == 10800
			    || (nTotal > 10800 && nTotal % 36000 == 0))
				SaveLog ();
			// La zona horaria de CTimer (para las fechas de FatFs), cada minuto
			if (nTotal % 3600 == 0 && s_bClockSet)
				ApplyTimeZone ();     // el cambio de horario
			if (s_bPrefsDirty && nTotal % 60 == 0 && !UnderVoltageNow ())
				SavePrefs ();
			// El registro que esperó por la subtensión, en cuanto pase
			if (m_bLogPending && nTotal % 300 == 0)
				SaveLog ();

			// 60 imágenes por segundo exactas
			nNext += 1000000 / 60;
			if ((nFrames % 3) == 0) nNext += 1;      // 16666,67 us
			u64 now = CTimer::GetClockTicks64 ();
			if (now > nNext && now - nNext > 100000)
				nNext = now;
			while (now < nNext)              // la red trabaja mientras
			{
				m_Scheduler.Yield ();
				now = CTimer::GetClockTicks64 ();
			}
		}
		return ShutdownHalt;
	}

private:
	// Diagnóstico: las imágenes que tardan en emularse más de lo que dura una
	// (16,7 ms), resumidas en una línea por segundo como mucho: cuántas, la
	// peor, el pc al acabar (dice qué se estaba ejecutando) y lo que hizo el
	// JIT en ese segundo (instrucciones al intérprete, salidas al despachador,
	// accesos a memoria por el camino lento, bloques traducidos, vaciados).
	void SlowFrames (u64 tEmu)
	{
		static unsigned nSlow, nMax, nFrames;
		static u64 tSum, nCyc0;
		static jit_stats s0;
		if (nFrames == 0)
		{
			s0 = *jit_get_stats ();
			nCyc0 = m_pMachine->cpu.instret;
			tSum = 0;
		}
		nFrames++;
		tSum += tEmu;
		if (tEmu > 16667)
		{
			nSlow++;
			if (tEmu > nMax) nMax = (unsigned) tEmu;
		}
		if (nFrames < 60) return;
		if (nSlow)
		{
			const jit_stats *s = jit_get_stats ();
			m_Logger.Write (FromKernel, LogNotice,
				"lentas %u/60 (peor %u us, emular %u ms/s), pc %08X, %u M ciclos;"
				" interp %u, salidas %u, mem lenta %u, servicios %u, time_us %u, bloques %u, vaciados %u",
				nSlow, nMax, (unsigned) (tSum / 1000), rv_get_pc (&m_pMachine->cpu),
				(unsigned) ((m_pMachine->cpu.instret - nCyc0) / 1000000),
				(unsigned) (s->interp - s0.interp), (unsigned) (s->exits - s0.exits),
				(unsigned) (s->slowmem - s0.slowmem), (unsigned) (s->customs - s0.customs),
				(unsigned) (s->fasttime - s0.fasttime), s->blocks - s0.blocks, s->flushes - s0.flushes);
		}
		nSlow = nMax = nFrames = 0;
	}

	// El registro (lo que saldría por el puerto serie) al final de
	// SD:/zxvpi.txt, que se empieza de nuevo en cada arranque.
	// Un paso del arranque: al registro y, con la tarjeta montada, a zxvpi.txt ya
	void Step (const char *pFmt, ...)
	{
		va_list va;
		va_start (va, pFmt);
		CString Msg;
		Msg.FormatV (pFmt, va);
		va_end (va);
		m_Logger.Write (FromKernel, LogNotice, "%s", (const char *) Msg);
		if (m_bCard) SaveLog ();
	}

	void SaveLog (boolean bForce = FALSE)
	{
		if (!bForce && UnderVoltageNow ())
		{
			if (!m_bLogPending)
				m_Logger.Write (FromKernel, LogNotice, "subtension: el registro espera para no escribir en la tarjeta");
			m_bLogPending = TRUE;
			return;
		}
		m_bLogPending = FALSE;
		static char Buf[4096];
		FIL f;
		BYTE mode = m_bLogStarted ? (FA_WRITE | FA_OPEN_APPEND) : (FA_WRITE | FA_CREATE_ALWAYS);
		if (f_open (&f, "SD:/zxvpi.txt", mode) != FR_OK) return;
		m_bLogStarted = TRUE;
		int n;
		while ((n = m_Logger.Read (Buf, sizeof Buf, TRUE)) > 0)
		{
			UINT w;
			f_write (&f, Buf, (UINT) n, &w);
		}
		f_close (&f);
	}

	// La red, para la hora: WiFi si SD:/wpa_supplicant.conf tiene una red;
	// si no, el cable (cuando aparezca eth0). zxvnet=wlan|eth|off lo fuerza.
	void StartNetwork (void)
	{
		const char *pMode = m_Options.GetAppOptionString ("zxvnet", "auto");
		if (strcmp (pMode, "off") == 0) return;
		// auto: el WiFi aunque no haya red (se elige desde la ROM, EDIT >
		// Wi-Fi); el cable solo con zxvnet=eth.
		char SSID[33];
		boolean bWLAN = strcmp (pMode, "eth") != 0;
		if (bWLAN)
		{
			m_pWLAN = new CBcm4343Device (WLAN_FIRMWARE);
			if (!m_pWLAN || !m_pWLAN->Initialize ())
			{
				m_Logger.Write (FromKernel, LogError, "WiFi: no arranca el chip (firmware en %s?)",
						WLAN_FIRMWARE);
				return;
			}
			const u8 *pMAC = m_pWLAN->GetMACAddress ()->Get ();
			CString Name;
			Name.Format ("ZX-V-%02X%02X", pMAC[4], pMAC[5]);
			strncpy (s_WiFiName, Name, sizeof s_WiFiName - 1);
			// Sin red (o con la del ejemplo): un fichero sin ninguna
			if (!ReadSSID (WLAN_CONFIG, SSID, sizeof SSID) || strcmp (SSID, WLAN_UNSET_SSID) == 0)
			{
				WriteWLANConfig (0, 0);
				strcpy (SSID, "");
			}
			m_pNet = new CNetSubSystem (0, 0, 0, 0, s_WiFiName, NetDeviceTypeWLAN);
			if (!m_pNet || !m_pNet->Initialize (FALSE)) { m_pNet = 0; return; }
			m_pWPA = new CWPASupplicant (WLAN_CONFIG);
			if (!m_pWPA || !m_pWPA->Initialize ())
			{
				m_Logger.Write (FromKernel, LogError, "WiFi: no arranca wpa_supplicant");
				m_pWPA = 0;
				return;
			}
			s_pWiFiNet = m_pNet;
			if (SSID[0])
				m_Logger.Write (FromKernel, LogNotice, "WiFi (%s): conectando a \"%s\"", s_WiFiName, SSID);
			else
				m_Logger.Write (FromKernel, LogNotice, "WiFi (%s): sin red; se elige en EDIT > Wi-Fi", s_WiFiName);
		}
		else
		{
			m_pNet = new CNetSubSystem (0, 0, 0, 0, "zxv", NetDeviceTypeEthernet);
			if (!m_pNet || !m_pNet->Initialize (FALSE)) { m_pNet = 0; return; }
			m_Logger.Write (FromKernel, LogNotice, "red por cable: esperando conexion");
		}
		new CClockTask (m_pNet, m_Options.GetAppOptionString ("zxvntp", "pool.ntp.org"));
	}

	// Texto en la pantalla del kernel (fuente de Circle, 8x16, ASCII)
	void DrawText (unsigned x, unsigned y, const char *pText, u16 nColor, unsigned nScale = 1)
	{
		static CCharGenerator Font;
		u16 *pFB = (u16 *) (uintptr) m_pFrameBuffer->GetBuffer ();
		unsigned nPitch = m_pFrameBuffer->GetPitch () / 2;
		unsigned W = Font.GetCharWidth (), H = Font.GetCharHeight ();
		for (; *pText; pText++, x += W * nScale)
			for (unsigned cy = 0; cy < H; cy++)
			{
				CCharGenerator::TPixelLine Line = Font.GetPixelLine (*pText, cy);
				for (unsigned cx = 0; cx < W; cx++)
					if (Font.GetPixel (cx, Line))
						for (unsigned sy = 0; sy < nScale; sy++)
							for (unsigned sx = 0; sx < nScale; sx++)
							{
								unsigned px = x + cx * nScale + sx, py = y + cy * nScale + sy;
								if (px < ZXV_OUT_W && py < ZXV_OUT_H)
									pFB[py * nPitch + px] = nColor;
							}
			}
	}

	// No hay rom.bin en la tarjeta: se explica en pantalla cómo bajarla, y
	// la máquina se queda ahí (con el registro guardado en zxvpi.txt)
	void NoRomScreen (void)
	{
		m_Logger.Write (FromKernel, LogNotice, "ZXV-Pi: falta rom.bin en la tarjeta; aviso en pantalla");
		u16 *pFB = (u16 *) (uintptr) m_pFrameBuffer->GetBuffer ();
		unsigned nPitch = m_pFrameBuffer->GetPitch () / 2;
		for (unsigned y = 0; y < ZXV_OUT_H; y++)
			for (unsigned x = 0; x < ZXV_OUT_W; x++)
				pFB[y * nPitch + x] = 0x0008;           // azul muy oscuro
		if (m_nPages == 2)
			m_pFrameBuffer->SetVirtualOffset (0, 0);

		const u16 White = 0xFFFF, Yellow = 0xFFE0, Cyan = 0x07FF, Grey = 0xBDF7;
		DrawText (48,  40, "ZXV-Pi", Cyan, 3);
		DrawText (48, 110, "Falta la ROM de ZX-V", Yellow, 2);
		DrawText (48, 150, "No hay rom.bin en la tarjeta. La ROM no va en el paquete:", White);
		DrawText (48, 170, "hay que bajarla de la pagina oficial de ZX-V.", White);
		DrawText (48, 210, "1. Pon esta tarjeta en el PC.", White);
		DrawText (48, 230, "2. Desde la carpeta del zip de ZXV-Pi, ejecuta:", White);
		DrawText (64, 255, "Windows:", White);
		DrawText (64, 275, "powershell -ExecutionPolicy Bypass -File obtener_rom.ps1 E:\\", Yellow);
		DrawText (64, 300, "Con Python:  python obtener_rom.py E:\\", Yellow);
		DrawText (48, 330, "   (cambia E: por la letra de la tarjeta)", Grey);
		DrawText (48, 360, "3. Vuelve a poner la tarjeta en la Pi.", White);
		DrawText (48, 410, "La ROM es de Cronomantic: github.com/cronomantic/ZX-V", Grey);
		DrawText (48, 430, "Mas detalles en LEEME.txt", Grey);

		for (unsigned n = 0;; n++)
		{
			CTimer::SimpleMsDelay (1000);
			if (m_bCard && (n == 10 || n == 60))
				SaveLog ();
		}
	}

	void PollKeyboard (void)
	{
#ifndef ZXV_NOUSB
		if (m_USBHCI.UpdatePlugAndPlay ())
#else
		if (0)
#endif
		{
			if (!m_pKeyboard)
			{
				m_pKeyboard = (CUSBKeyboardDevice *)
					CDeviceNameService::Get ()->GetDevice ("ukbd1", FALSE);
				if (m_pKeyboard)
				{
					s_bKeyboardGone = FALSE;
					m_pKeyboard->RegisterRemovedHandler (KeyboardRemoved);
					m_pKeyboard->RegisterKeyStatusHandlerRaw (KeyStatusRaw);
					m_Logger.Write (FromKernel, LogNotice, "teclado USB conectado");
					zxv_keyboard (m_pMachine, 1);
				}
			}
		}
		for (unsigned i = 0; i < MAX_PADS; i++)
		{
			if (s_pPad[i]) continue;
			CString Name;
			Name.Format ("upad%u", i + 1);
			CUSBGamePadDevice *pPad = (CUSBGamePadDevice *)
				CDeviceNameService::Get ()->GetDevice (Name, FALSE);
			if (!pPad) continue;
			s_pPad[i] = pPad;
			s_bPadGone[i] = FALSE;
			unsigned nProps = pPad->GetProperties ();
			s_bPadKnown[i] = (nProps & GamePadPropertyIsKnown) != 0;
			PadStatus (i, pPad->GetInitialState ());
			pPad->RegisterRemovedHandler (PadRemoved);
			pPad->RegisterStatusHandler (PadStatus);
			if (nProps & GamePadPropertyHasLED)     // el aro del de Xbox 360: su cuadrante
				pPad->SetLEDMode ((TGamePadLEDMode) (GamePadLEDModeOn1 + i));
			m_Logger.Write (FromKernel, LogNotice, "mando %u conectado (JOY%u)%s", i + 1, i,
					s_bPadKnown[i] ? "" : ", generico");
		}
		for (unsigned i = 0; i < MAX_PADS; i++)
		{
			if (s_bPadGone[i])
			{
				s_bPadGone[i] = FALSE;
				s_PadBits[i] = 0;
				m_Logger.Write (FromKernel, LogNotice, "mando %u desconectado", i + 1);
			}
			if (s_PadBits[i] != m_PadShown[i])
			{
				m_PadShown[i] = s_PadBits[i];
				zxv_joy (m_pMachine, (int) i, m_PadShown[i]);
			}
		}

		if (m_pKeyboard && s_bKeyboardGone)
		{
			m_pKeyboard = 0;
			zxv_keyboard (m_pMachine, 0);
			m_Logger.Write (FromKernel, LogNotice, "teclado USB desconectado");
			memset (m_PrevKeys, 0, sizeof m_PrevKeys);
		}

		boolean bShutdown = FALSE;
		while (s_nRepTail != s_nRepHead)
		{
			const TKeyReport &r = s_Reports[s_nRepTail & 63];
			zxv_mods (m_pMachine, r.Mods);
			// Sueltas
			for (unsigned i = 0; i < 6; i++)
			{
				u8 k = m_PrevKeys[i];
				if (k < 4 || HasKey (r.Keys, k)) continue;
				zxv_key (m_pMachine, k, 0, 0);
			}
			// Pulsadas
			for (unsigned i = 0; i < 6; i++)
			{
				u8 k = r.Keys[i];
				if (k < 4 || HasKey (m_PrevKeys, k)) continue;
				// Ctrl+Alt+Fin: apagado ordenado (no llega a la máquina;
				// Ctrl+Alt+Supr es el reset de ZX-V)
				if (k == 0x4D && (r.Mods & 0x11) && (r.Mods & 0x44))
				{
					bShutdown = TRUE;
					continue;
				}
				if (k == 0x53) m_bNumLock = !m_bNumLock;
				zxv_key (m_pMachine, k, 1, zxv_key_char (ZXV_KB_ES, k, r.Mods, m_bNumLock));
			}
			memcpy (m_PrevKeys, r.Keys, 6);
			s_nRepTail++;
		}
		if (bShutdown)
			Shutdown ();
	}

	// Apagado ordenado: cierra los ficheros de la máquina, guarda el registro
	// y las preferencias, desmonta la tarjeta y dice que ya se puede
	// desenchufar. No vuelve.
	void Shutdown (void)
	{
		m_Logger.Write (FromKernel, LogNotice, "apagado ordenado (Ctrl+Alt+Fin)%s", PowerState ());
		if (m_pSound) m_pSound->Cancel ();
		if (m_bCard)
		{
			fs_fatfs_close_all ();
			if (s_bPrefsDirty) SavePrefs ();
			SaveLog (TRUE);
			f_mount (0, "SD:", 0);
			m_bCard = FALSE;
		}

		u16 *pFB = (u16 *) (uintptr) m_pFrameBuffer->GetBuffer ();
		unsigned nPitch = m_pFrameBuffer->GetPitch () / 2;
		for (unsigned y = 0; y < ZXV_OUT_H; y++)
			for (unsigned x = 0; x < ZXV_OUT_W; x++)
				pFB[y * nPitch + x] = 0x0000;
		if (m_nPages == 2)
			m_pFrameBuffer->SetVirtualOffset (0, 0);
		DrawText (48, 180, "ZXV-Pi apagado", 0x07FF, 3);
		DrawText (48, 260, "La tarjeta esta cerrada: ya puedes desenchufar la Pi.", 0xFFFF);
		DrawText (48, 290, "Para volver a encenderla, desenchufala y vuelve a enchufarla.", 0xBDF7);

		for (;;)
			CTimer::SimpleMsDelay (1000);
	}

	CActLED			m_ActLED;
	CKernelOptions		m_Options;
	CDeviceNameService	m_DeviceNameService;
	CCPUThrottle		m_CPUThrottle;
	CSerialDevice		m_Serial;
	CExceptionHandler	m_ExceptionHandler;
	CInterruptSystem	m_Interrupt;
	CTimer			m_Timer;
	CLogger			m_Logger;
	CUSBHCIDevice		m_USBHCI;
	CEMMCDevice		m_EMMC;
	CScheduler		m_Scheduler;
	CNetSubSystem	       *m_pNet = 0;
	CBcm4343Device	       *m_pWLAN = 0;
	CWPASupplicant	       *m_pWPA = 0;
	FATFS			m_FileSystem;
	const zxv_fsops	       *m_pSD = 0;
	boolean			m_bCard = FALSE;
	boolean			m_bLogPending = FALSE;	// el registro esperó por la subtensión	// la SD montada (para zxvpi.txt)
	unsigned		m_nPages = 2;		// páginas de la pantalla (doble búfer)
	CBcmFrameBuffer	       *m_pFrameBuffer;
	CSoundBaseDevice       *m_pSound;
	CUSBKeyboardDevice     *m_pKeyboard;
	zxv_machine	       *m_pMachine;
	u64			m_nInstret0 = 0;
	unsigned		m_nDebug = 0;
	u8			m_PrevKeys[6] = {0};
	u16			m_PadShown[MAX_PADS] = {0};
	boolean			m_bNumLock = TRUE;
	boolean			m_bLogStarted = FALSE;
};

int main (void)
{
	CKernel Kernel;
	if (!Kernel.Initialize ())
	{
		halt ();
		return EXIT_HALT;
	}
	TShutdownMode ShutdownMode = Kernel.Run ();
	switch (ShutdownMode)
	{
	case ShutdownReboot:
		reboot ();
		return EXIT_REBOOT;
	case ShutdownHalt:
	default:
		halt ();
		return EXIT_HALT;
	}
}
