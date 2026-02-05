/*
 * Pomodoro2.c
 *
 * Created: 04/02/2026 11:02:41
 * Author : Érica
 */ 

#define F_CPU 16000000UL

#include <avr/io.h>
#include <avr/interrupt.h>
#include <stdint.h>

/*
Pomodoro Buddy (ATmega328P)
- GPIO: LEDs + botão + buzzer
- Timer1 CTC: interrupção a cada 1ms -> gera tick de 1s
- INT0: botão (borda de descida)
- Timer0 Fast PWM: PD6 (OC0A) LED progresso / PD5 (OC0B) buzzer beep
*/

#define LED_WORK   PB0
#define LED_BREAK  PB2
#define LED_PAUSE  PB4

#define BTN_PIN    PD2          // INT0
#define PWM_LED    PD6          // OC0A
#define PWM_BUZZ   PD5          // OC0B

// ======= tempos =======
// Comente/descomente para demo rápida em vídeo
#define DEMO_MODE 1

#if DEMO_MODE
#define WORK_SECONDS   15
#define BREAK_SECONDS  5
#else
#define WORK_SECONDS   (25u * 60u)
#define BREAK_SECONDS  (5u  * 60u)
#endif

typedef enum { IDLE=0, WORK, BREAK, PAUSED } state_t;

volatile uint32_t g_ms = 0;
volatile uint8_t  g_tick_1s = 0;
volatile uint8_t  g_button_event = 0;

// beep control
static uint32_t buzzer_until_ms = 0;

// state machine
static state_t state = IDLE;
static state_t resume_state = WORK;
static uint16_t remaining_s = 0;

// ======= util =======
static inline void leds_all_off(void) {
	PORTB &= ~((1<<LED_WORK) | (1<<LED_BREAK) | (1<<LED_PAUSE));
}

static inline void set_led_work(void) {
	leds_all_off();
	PORTB |= (1<<LED_WORK);
}

static inline void set_led_break(void) {
	leds_all_off();
	PORTB |= (1<<LED_BREAK);
}

static inline void set_led_pause_on(void) {
	PORTB |= (1<<LED_PAUSE);
}

static inline void set_led_pause_off(void) {
	PORTB &= ~(1<<LED_PAUSE);
}

static inline uint8_t button_is_pressed(void) {
	return ( (PIND & (1<<BTN_PIN)) == 0 ); // pull-up: pressionado = 0
}

static void buzzer_beep(uint16_t duration_ms) {
	// Timer0 OC0B (PD5): duty 50% para beep simples
	OCR0B = 128;
	buzzer_until_ms = g_ms + duration_ms;
}

static void buzzer_update(void) {
	if (buzzer_until_ms != 0 && (int32_t)(g_ms - buzzer_until_ms) >= 0) {
		OCR0B = 0;
		buzzer_until_ms = 0;
	}
}

static void reset_to_idle(void) {
	state = IDLE;
	remaining_s = 0;
	resume_state = WORK;
	leds_all_off();
	OCR0B = 0; // buzzer off
}

// ======= ISR =======
// Timer1 compare a cada 1ms (CTC)
ISR(TIMER1_COMPA_vect) {
	g_ms++;
	if ((g_ms % 1000u) == 0u) {
		g_tick_1s = 1;
	}
}

// INT0: botão (borda de descida) + debounce por tempo
ISR(INT0_vect) {
	static uint32_t last_ms = 0;
	uint32_t now = g_ms;

	// debounce ~50ms
	if ((now - last_ms) < 50u) return;
	last_ms = now;

	g_button_event = 1;
}

// ======= init hardware =======
static void gpio_init(void) {
	// LEDs em PORTB
	DDRB |= (1<<LED_WORK) | (1<<LED_BREAK) | (1<<LED_PAUSE);
	leds_all_off();

	// Botão PD2 (entrada) com pull-up
	DDRD &= ~(1<<BTN_PIN);
	PORTD |= (1<<BTN_PIN);

	// PWM outputs PD6/PD5
	DDRD |= (1<<PWM_LED) | (1<<PWM_BUZZ);
}

static void timer1_ctc_1ms_init(void) {
	// Timer1 em CTC, interrupção a cada 1ms
	// Prescaler 64: f_timer = 16MHz/64 = 250kHz
	// 1ms => 250 contagens => OCR1A = 249
	TCCR1A = 0;
	TCCR1B = 0;
	TCCR1B |= (1<<WGM12);              // CTC
	TCCR1B |= (1<<CS11) | (1<<CS10);   // prescaler 64
	OCR1A = 249;
	TIMSK1 |= (1<<OCIE1A);             // enable interrupt compare A
}

static void pwm_timer0_init(void) {
	// Fast PWM TOP=0xFF, não invertido em OC0A (PD6) e OC0B (PD5)
	// prescaler = 64, fpwm ~ 16MHz/(256*64) = 976Hz (ok p/ LED e beep simples)
	TCCR0A = (1<<COM0A1) | (1<<COM0B1) | (1<<WGM01) | (1<<WGM00);
	TCCR0B = (1<<CS01) | (1<<CS00);

	OCR0A = 0; // LED progresso começa apagado
	OCR0B = 0; // buzzer off
}

// ======= app logic =======
static void update_pwm_led(void) {
	if (state == IDLE) {
		// "breathing" simples (triangular) usando g_ms
		uint16_t t = (uint16_t)((g_ms / 10u) % 512u); // passo 10ms
		uint8_t duty = (t < 256u) ? (uint8_t)t : (uint8_t)(511u - t);
		OCR0A = duty;
		} else if (state == WORK) {
		uint16_t done = (WORK_SECONDS > remaining_s) ? (WORK_SECONDS - remaining_s) : 0;
		OCR0A = (uint8_t)((uint32_t)done * 255u / WORK_SECONDS);
		} else if (state == BREAK) {
		uint16_t done = (BREAK_SECONDS > remaining_s) ? (BREAK_SECONDS - remaining_s) : 0;
		OCR0A = (uint8_t)((uint32_t)done * 255u / BREAK_SECONDS);
	}
	// PAUSED: mantém o último OCR0A (congela o progresso)
}

static void handle_button(void) {
	g_button_event = 0;

	// Se segurar 2s => reset
	uint32_t t0 = g_ms;
	while (button_is_pressed()) {
		if ((g_ms - t0) >= 2000u) {
			reset_to_idle();
			buzzer_beep(150);
			return;
		}
	}

	// clique curto: start/pause/resume
	if (state == IDLE) {
		state = WORK;
		remaining_s = WORK_SECONDS;
		set_led_work();
		buzzer_beep(120);
		} else if (state == PAUSED) {
		state = resume_state;
		if (state == WORK) set_led_work();
		else set_led_break();
		buzzer_beep(80);
		} else {
		// WORK ou BREAK -> PAUSED
		resume_state = state;
		state = PAUSED;
		// não apaga LED de work/break, só liga o amarelo piscante
	}
}

static void tick_1s_task(void) {
	g_tick_1s = 0;

	if (state == WORK || state == BREAK) {
		if (remaining_s > 0) remaining_s--;

		if (remaining_s == 0) {
			if (state == WORK) {
				state = BREAK;
				remaining_s = BREAK_SECONDS;
				set_led_break();
				buzzer_beep(400);
				} else {
				state = WORK;
				remaining_s = WORK_SECONDS;
				set_led_work();
				buzzer_beep(700);
			}
		}
	}
}

static void pause_blink_task(void) {
	if (state == PAUSED) {
		// pisca amarelo a cada 250ms
		if (((g_ms / 250u) & 1u) == 0u) set_led_pause_on();
		else set_led_pause_off();
		} else {
		set_led_pause_off();
	}
}

int main(void) {
	gpio_init();
	pwm_timer0_init();
	timer1_ctc_1ms_init();

	// INT0 (PD2): borda de descida
	EICRA = (1<<ISC01);
	EIMSK = (1<<INT0);

	sei();

	reset_to_idle();

	while (1) {
		if (g_button_event) handle_button();
		if (g_tick_1s) tick_1s_task();

		pause_blink_task();
		update_pwm_led();
		buzzer_update();
	}
}

