//
// kernel.cpp -- banco de velocidad del intérprete RV32 (perfil ZX-V) en la
// Raspberry Pi 3B, sobre Circle (AArch32).  Ejecuta CoreMark dentro del
// intérprete y muestra en HDMI: MIPS, iteraciones/s, reloj del ARM,
// temperatura y estado de "throttling" (subtensión / temperatura).
//
#include <circle/actled.h>
#include <circle/koptions.h>
#include <circle/devicenameservice.h>
#include <circle/cputhrottle.h>
#include <circle/screen.h>
#include <circle/serial.h>
#include <circle/exceptionhandler.h>
#include <circle/interrupt.h>
#include <circle/timer.h>
#include <circle/logger.h>
#include <circle/bcmpropertytags.h>
#include <circle/startup.h>
#include <circle/string.h>
#include <circle/util.h>
#include <circle/new.h>
#include <circle/types.h>

extern "C" {
#include "rv32.h"
#include "coremark_bin.h"
#include "isatest_bin.h"
#ifdef __aarch64__
#include "jit_a64.h"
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

static CScreenDevice *s_pScreen;
static CSerialDevice *s_pSerial;

static void Out (const char *p, unsigned n)
{
	s_pScreen->Write (p, n);
	s_pSerial->Write (p, n);
}
static u64 s_MarkI0, s_MarkT0, s_MarkI, s_MarkT;
static int s_ExitCode;

static int Service (rv_cpu *c, int n)
{
	switch (n)
	{
	case 0:
		s_ExitCode = (int) c->x[10];
		return 1;
	case 1: {
		char ch = (char) c->x[10];
		if (ch == '\n') Out ("\r", 1);
		Out (&ch, 1);
		break; }
	case 2:
		c->x[10] = CTimer::GetClockTicks ();
		break;
	case 3:
		if (c->x[10]) { s_MarkI0 = c->instret; s_MarkT0 = CTimer::GetClockTicks64 (); }
		else { s_MarkI = c->instret - s_MarkI0; s_MarkT = CTimer::GetClockTicks64 () - s_MarkT0; }
		break;
	default:
		return 1;
	}
	return 0;
}

#ifdef ZXV_TRACE
static unsigned s_nTrace;
static void Trace (int ev, uint32_t pc, uint32_t info)
{
	if (ev != 'F' || s_nTrace++ > 300) return;
	CString s;
	s.Format ("[%c %08X %X]\r\n", ev, pc, info);
	s_pSerial->Write ((const char *) s, s.GetLength ());
}
#endif

class CKernel
{
public:
	CKernel (void)
	:	m_Screen (m_Options.GetWidth (), m_Options.GetHeight ()),
		m_CPUThrottle (CPUSpeedMaximum),
		m_Timer (&m_Interrupt),
		m_Logger (m_Options.GetLogLevel (), &m_Timer)
	{
		m_ActLED.Blink (3);
	}

	boolean Initialize (void)
	{
		if (!m_Screen.Initialize ()) return FALSE;
		if (!m_Serial.Initialize (115200)) return FALSE;
		s_pSerial = &m_Serial;
		if (!m_Logger.Initialize (&m_Serial)) return FALSE;
		if (!m_Interrupt.Initialize ()) return FALSE;
		if (!m_Timer.Initialize ()) return FALSE;
		s_pScreen = &m_Screen;
		return TRUE;
	}

	void Print (const char *pFmt, ...)
	{
		va_list var;
		va_start (var, pFmt);
		CString s;
		s.FormatV (pFmt, var);
		va_end (var);
		s.Replace ("\n", "\r\n");
		Out ((const char *) s, s.GetLength ());
	}

	u32 Throttled (void)
	{
		TPropertyTagSimple t;
		t.nValue = 0;
		if (!m_Tags.GetTag (PROPTAG_GET_THROTTLED, &t, sizeof t, 4)) return 0xFFFFFFFF;
		return t.nValue;
	}

	void Status (const char *pWhen)
	{
		u32 th = Throttled ();
		Print ("%s: ARM %u MHz, %u C, throttled=0x%05X", pWhen,
		       m_CPUThrottle.GetClockRate () / 1000000, m_CPUThrottle.GetTemperature (), th);
		if (th != 0xFFFFFFFF)
		{
			if (th & 0x1) Print (" [SUBTENSION AHORA]");
			if (th & 0x2) Print (" [FRECUENCIA LIMITADA]");
			if (th & 0x4) Print (" [THROTTLING AHORA]");
			if (th & 0x10000) Print (" [hubo subtension]");
			if (th & 0x40000) Print (" [hubo throttling]");
			if (th == 0) Print (" [OK]");
		}
		Print ("\n");
	}

	// Ejecuta un programa invitado; devuelve el resultado de rv_run/jit_run
	int RunProgram (rv_cpu *c, const char *pName, const u8 *pBin, unsigned nLen, boolean bJIT)
	{
		memset (c->ram, 0, RV_RAM_SIZE);
		memset (c->x, 0, sizeof c->x);
		memcpy (c->ram + 0x34000, pBin, nLen);
		rv_flush_code (c);
#ifdef __aarch64__
		if (bJIT) jit_flush (c);
#endif
		c->instret = 0;
		s_MarkT = 0;
		rv_set_pc (c, 0x20034000);
		Print ("\n--- %s (%u bytes) con %s ---\n", pName, nLen, bJIT ? "JIT" : "interprete");

		u64 t0 = CTimer::GetClockTicks64 ();
		int r;
#ifdef __aarch64__
		if (bJIT)
			do {
				r = jit_run (c, 1 << 22);
#ifdef ZXV_TRACE
				CString s; s.Format ("<%u M pc %08X>\r\n", (unsigned) (c->instret >> 20), rv_get_pc (c));
				s_pSerial->Write ((const char *) s, s.GetLength ());
#endif
			} while (r == RV_BUDGET);
		else
#endif
			do r = rv_run (c, 1 << 20); while (r == RV_BUDGET);
		u64 t1 = CTimer::GetClockTicks64 ();

		if (r == RV_FAULT)
			Print ("FALLO: causa %u tval 0x%08X pc 0x%08X\n", c->cause, c->tval, rv_get_pc (c));
		Print ("Total: %u M instrucciones en %u ms\n",
		       (unsigned) (c->instret / 1000000), (unsigned) ((t1 - t0) / 1000));
#ifdef __aarch64__
		if (bJIT)
		{
			const jit_stats *st = jit_get_stats ();
			Print ("JIT: %u bloques, %u KB de codigo, %u enlaces, %u vaciados, %u instr. interpretadas\n",
			       st->blocks, st->code_bytes / 1024, st->links, st->flushes, (unsigned) st->interp);
		}
#endif
		if (s_MarkT)
		{
			unsigned mips10 = (unsigned) (s_MarkI * 10 / s_MarkT);
			Print ("\n>>> Velocidad: %u.%u MIPS  (referencia ZX-V: Hazard3 a 144 MHz)\n",
			       mips10 / 10, mips10 % 10);
			if (mips10 >= 1440)
				Print (">>> %u.%u veces la velocidad de reloj de la maquina real.\n",
				       mips10 / 1440, (mips10 / 144) % 10);
			else
				Print (">>> %u%% de la velocidad de reloj de la maquina real.\n", mips10 * 10 / 144);
		}
		return r;
	}

	void Run (void)
	{
		Print ("\nZXV-Pi: banco RV32 (perfil ZX-V) - Raspberry Pi 3B\n");
		Print ("==================================================\n");
		m_Timer.MsDelay (2000);
		Status ("Inicio");

		static rv_cpu cpu;
		if (rv_init (&cpu) != 0) { Print ("Sin memoria\n"); return; }
		cpu.custom = Service;
		boolean bJIT = FALSE;
#ifdef __aarch64__
		if (jit_init (&cpu) != 0) { Print ("Sin memoria para el JIT\n"); return; }
		bJIT = TRUE;
#ifdef ZXV_TRACE
		jit_trace = Trace;
#endif
#endif
		RunProgram (&cpu, "isatest", isatest_bin, isatest_bin_len, bJIT);
		RunProgram (&cpu, "CoreMark", coremark_bin, coremark_bin_len, bJIT);

		Status ("Final ");
		Print ("\nPuedes apagar la Pi. (La linea de estado se actualiza cada 5 s.)\n");

		for (;;)
		{
			m_Timer.MsDelay (5000);
			Status ("Ahora ");
		}
	}

private:
	CActLED			m_ActLED;
	CKernelOptions		m_Options;
	CDeviceNameService	m_DeviceNameService;
	CScreenDevice		m_Screen;
	CSerialDevice		m_Serial;
	CExceptionHandler	m_ExceptionHandler;
	CInterruptSystem	m_Interrupt;
	CCPUThrottle		m_CPUThrottle;
	CTimer			m_Timer;
	CLogger			m_Logger;
	CBcmPropertyTags	m_Tags;
};

int main (void)
{
	CKernel Kernel;
	if (!Kernel.Initialize ())
	{
		halt ();
		return EXIT_HALT;
	}
	Kernel.Run ();
	halt ();
	return EXIT_HALT;
}
