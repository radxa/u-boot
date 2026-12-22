/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef __PCI_PWRCTRL_H
#define __PCI_PWRCTRL_H

#include <time.h>
#include <dm/ofnode.h>
#include <linux/delay.h>

/* PCI Express Card Electromechanical Specification, T_PVPERL */
#define PCIE_T_PVPERL_US	100000

struct udevice;

/**
 * pci_pwrctrl_wait_for_perst() - Wait until PERST# may be deasserted
 * @start: Value of timer_get_us() when power became stable
 *
 * Account for time spent configuring the device while it was in reset.
 */
static inline void pci_pwrctrl_wait_for_perst(ulong start)
{
	ulong elapsed = timer_get_us() - start;

	if (elapsed < PCIE_T_PVPERL_US)
		udelay(PCIE_T_PVPERL_US - elapsed);
}

/**
 * pci_pwrctrl_power_on() - Prepare a PCIe device before link training
 * @host: Host controller
 * @port: Root port node describing the device on its secondary bus
 * @seqp: Returns the power sequencer or NULL if none is needed
 *
 * The host must keep PERST# asserted until the sequence has completed.
 *
 * Return: 0 on success or a negative error if the device could not be powered
 */
int pci_pwrctrl_power_on(struct udevice *host, ofnode port, struct udevice **seqp);

/**
 * pci_pwrctrl_power_off() - Undo a successful power-on sequence
 * @seq: Power sequencer returned by pci_pwrctrl_power_on(), or NULL
 *
 * Return: 0 on success, or a negative error on failure
 */
int pci_pwrctrl_power_off(struct udevice *seq);

#endif
