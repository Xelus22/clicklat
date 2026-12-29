#include "console.h"

#include "capture.h"
#include "cdc.h"
#include "prof.h"
#include "strobe.h"
#include "system.h"
#include "text.h"
#include "trigger.h"
#include "usbh.h"

static struct measure *ms;
static uint8_t rising, dump;
static enum pull pull;
static enum lamp lamp;

/* ---- what the board prints. web/index.html reads these lines ---- */

COLD void console_device(void)
{
	static const char *const speed[] = { "full speed", "high speed", "low speed", "?" };

	if (usbh_state() == USBH_READY) {
		out_s("# device ");
		out_hex(g_dev.vid, 4);
		out_s(":");
		out_hex(g_dev.pid, 4);
		out_s(" \"");
		out_s(g_dev.name);
		out_s("\", ");
		out_s(speed[g_dev.speed]);
		out_s(", interface ");
		out_u(g_dev.itf);
		out_s(", polled every ");
		out_u(g_dev.interval * 125u);
		out_s(" us, ");
		out_u(g_dev.mouse.buttons);
		out_s(" buttons, report ID ");
		out_u(g_dev.mouse.report_id);
	} else if (usbh_state() == USBH_FAILED) {
		out_s("# device not usable: ");
		out_s(g_dev.error);
	} else {
		out_s("# no device on P6");
	}
	out_end();
}

static void show_input(void)
{
	static const char *const pulls[] = { "no pull", "pull-up", "pull-down" };

	out_s("# input PA0: press = ");	/* web/index.html reads these lines */
	out_s(rising ? "rising" : "falling");
	out_s(" edge, ");
	out_s(pulls[pull]);
	out_s(", now ");
	out_s(capture_level() ? "high" : "low");
	out_s(" | timing ");
	out_s(ms->motion ? "motion" : "clicks");
	out_s(" | auto-trigger ");
	out_s(trigger_on() ? "on" : "off");
	out_end();
}

static void show_lamp(void)
{
	uint32_t period = strobe_period();

	out_s("# switch lamp PB0: ");
	if (lamp == LAMP_UNUSED) {
		out_s("not used");
	} else {
		out_s(lamp == LAMP_HIGH ? "lit = high, " : "lit = low, ");
		if (period != 0u) {
			out_s("pulse every ");
			out_d1(pair_ticks_dus((int32_t)period, TICKS_PER_US));
			out_s(" us");
		} else {
			out_s("no pulses");
		}
		out_s(" | hidden time avg ");
		out_d1(pair_dus(ms->hidden_mean, TICKS_PER_US));
		out_s(" us over ");
		out_u(ms->hidden_n);
		out_s(" clicks");
	}
	out_end();
}

static void show_setup(void)
{
	show_input();
	show_lamp();
}

static void show_stats(void)
{
	out_s("# n ");
	out_u(ms->pair.n);
	out_s(", avg ");
	out_d1(pair_dus(ms->pair.mean, TICKS_PER_US));
	out_s(", stdev ");
	out_d1(pair_stdev_dus(&ms->pair, TICKS_PER_US));
	out_s(", min ");
	out_d1(pair_ticks_dus(ms->pair.min, TICKS_PER_US));
	out_s(", max ");
	out_d1(pair_ticks_dus(ms->pair.max, TICKS_PER_US));
	out_s(ms->motion ? " us | movements without report " : " us | clicks without report ");
	out_u(ms->pair.missed);
	out_s(ms->motion ? ", reports without edge " : ", reports without click ");
	out_u(ms->pair.orphan);
	out_end();
	out_s("# usb: reports ");
	out_u(usbh_counts()->reports);
	out_s(", empty polls ");
	out_u(usbh_counts()->naks);
	out_s(", errors ");
	out_u(usbh_counts()->errors);
	out_s(", repeats ");
	out_u(usbh_counts()->dups);
	out_s(", overruns ");
	out_u(usbh_counts()->overruns);
	out_end();
}

#if PROFILE
struct prof g_prof[PROF_N];

/* Cycles from the first instruction of each path to its last, since the last 's'. */
static void show_profile(void)
{
	static const char *const names[] = { "usb interrupt", "edge interrupt", "loop pass" };
	struct prof p;
	uint32_t k;

	for (k = 0; k < PROF_N; k++) {
		irq_off(IRQ_USBHS);
		irq_off(IRQ_TIM2);
		p = g_prof[k];
		g_prof[k] = (struct prof){ 0 };
		irq_on(IRQ_TIM2);
		irq_on(IRQ_USBHS);
		out_s("# cycles, ");
		out_s(names[k]);
		out_s(HOT_RAM ? " (RAM): min " : " (flash): min ");
		out_u(p.min);
		out_s(", avg ");
		out_d1(p.n != 0u ? (int32_t)((uint64_t)p.sum * 10u / p.n) : 0);
		out_s(", max ");
		out_u(p.max);
		out_s(", n ");
		out_u(p.n);
		out_end();
	}
}
#endif

static void show_header(void)
{
	out_s("n,latency_us,avg_us,stdev_us,min_us,max_us,hidden_us");
	out_end();
}

static void show_help(void)
{
	out_s("# clicklat. Keys: s status, c clear, t auto-trigger, e edge, p pull, o switch lamp on PB0, m clicks/motion, "
	      "d dump 16 reports, r reconnect device, ? help");
	out_end();
}

COLD void console_sample(void)
{
	out_u(ms->pair.n);
	out_s(",");
	out_d1(pair_ticks_dus(ms->pair.last, TICKS_PER_US));
	out_s(",");
	out_d1(pair_dus(ms->pair.mean, TICKS_PER_US));
	out_s(",");
	out_d1(pair_stdev_dus(&ms->pair, TICKS_PER_US));
	out_s(",");
	out_d1(pair_ticks_dus(ms->pair.min, TICKS_PER_US));
	out_s(",");
	out_d1(pair_ticks_dus(ms->pair.max, TICKS_PER_US));
	out_s(",");
	if (ms->hidden >= 0)
		out_d1(pair_ticks_dus(ms->hidden, TICKS_PER_US));
	out_end();
}

/* Movements need every report, clicks only those with a change. */
static void want_reports(void)
{
	usbh_want_all(ms->motion || dump != 0u);
}

COLD void console_missed(void)
{
	out_s(ms->motion ? "# movement" : "# click");
	out_s(" without a report within 500 ms");
	out_end();
}

static COLD void dump_report(const uint8_t *data, uint8_t len)
{
	uint8_t k;

	dump--;
	want_reports();
	out_s("# report");
	for (k = 0; k < len; k++) {
		out_s(" ");
		out_hex(data[k], 2);
	}
	out_end();
}

void console_report(const uint8_t *data, uint8_t len)
{
	if (UNLIKELY(dump != 0u))
		dump_report(data, len);
}

/* ---- commands ---- */

/* After a change of the input: results from before and after must not mix. */
static void new_run(void)
{
	capture_config(rising, pull, MS(ms->motion ? MEASURE_MOTION_REST_MS : MEASURE_CLICK_REST_MS));
	measure_clear(ms);
	show_setup();
	show_header();
}

static void command(int c)
{
	switch (c) {
	case 's':
		console_device();
		show_setup();
		show_stats();
#if PROFILE
		show_profile();
#endif
		break;
	case 'c':
		measure_clear(ms);
		show_header();
		break;
	case 't':
		trigger_set(!trigger_on());
		show_setup();
		break;
	case 'e':
		rising ^= 1u;
		new_run();
		break;
	case 'p':
		pull = (enum pull)((pull + 1) % 3);
		new_run();
		break;
	case 'o':
		lamp = (enum lamp)((lamp + 1) % 3);
		strobe_config(lamp);
		new_run();
		break;
	case 'm':
		measure_mode(ms, !ms->motion);
		want_reports();
		trigger_set(0);		/* PA1 may still be wired for the other mode */
		new_run();
		break;
	case 'd':
		dump = 16;
		want_reports();
		break;
	case 'r':
		usbh_restart();
		break;
	case '?':
	case 'h':
		show_help();
		break;
	default:
		break;
	}
}

void console_init(struct measure *m)
{
	ms = m;
	strobe_config(lamp);
	capture_config(rising, pull, MS(MEASURE_CLICK_REST_MS));
	if (g_fault.magic == FAULT_MAGIC) {
		out_s("# previous run crashed: mcause ");
		out_hex(g_fault.mcause, 8);
		out_s(", mepc ");
		out_hex(g_fault.mepc, 8);
		out_end();
	}
	g_fault.magic = 0;
	show_header();
}

static COLD void service(void)
{
	int c;

	while ((c = cdc_getc()) >= 0)
		command(c);
	if (cdc_opened()) {
		show_help();
		console_device();
		show_setup();
		show_header();
	}
}

void console_service(void)
{
	if (UNLIKELY(cdc_waiting()))
		service();
}
