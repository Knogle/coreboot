/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef AMD_VERMEER_IRQ_PROBE_H
#define AMD_VERMEER_IRQ_PROBE_H

/* Test whether the BSP accepts a LAPIC timer interrupt and a fixed self-IPI. */
#if CONFIG(VERMEER_IRQ_PROBE)
void vermeer_irq_probe(const char *where);
void vermeer_irq_events(const char *where);
extern volatile uint32_t vermeer_irqp_last_timer, vermeer_irqp_last_ipi, vermeer_irqp_last_events;
#else
static inline void vermeer_irq_probe(const char *where) {}
static inline void vermeer_irq_events(const char *where) {}
#endif

#endif
