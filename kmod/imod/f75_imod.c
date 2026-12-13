// SPDX-License-Identifier: GPL-2.0
/*
 * f75_imod: shorten the xHCI interrupt moderation (IMOD) of the controller the AULA F75 is on, for a bounded time.
 *
 * The controller holds back an interrupt until IMODI x 250 ns have passed since the last one (Linux sets 40 us).
 * This module writes one register, IR0 IMOD of that controller, and nothing else: no URBs, no endpoint changes,
 * no loops. It checks the controller's capability registers and the current IMOD value first and writes nothing
 * if they look wrong. The old value is written back after `secs` seconds (default 60, max 600) and on unload.
 *
 *   insmod f75_imod.ko [imod_ns=0] [secs=60] [dry=1]       dry=1: only read and print, write nothing
 */
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/spinlock.h>
#include <linux/timer.h>
#include <linux/usb.h>
#include <linux/usb/hcd.h>

static unsigned int imod_ns;
module_param(imod_ns, uint, 0444);
MODULE_PARM_DESC(imod_ns, "new moderation interval in ns (0 = none, rounded down to 250 ns, max 40000)");
static unsigned int secs = 60;
module_param(secs, uint, 0444);
MODULE_PARM_DESC(secs, "restore the old value after this many seconds (1..600)");
static bool dry;
module_param(dry, bool, 0444);
MODULE_PARM_DESC(dry, "only read and print");
static ushort vid = 0x0c45, pid = 0x800a;
module_param(vid, ushort, 0444);
module_param(pid, ushort, 0444);

static struct usb_hcd *hcd;
static void __iomem *imod_reg;
static u32 old_val;
static bool changed;
static DEFINE_SPINLOCK(lock);
static struct timer_list restore_timer;

static int find_kbd(struct usb_device *udev, void *data)
{
	struct usb_device **out = data;

	if (!*out && le16_to_cpu(udev->descriptor.idVendor) == vid &&
	    le16_to_cpu(udev->descriptor.idProduct) == pid)
		*out = usb_get_dev(udev);
	return 0;
}

static void restore(const char *why)
{
	unsigned long flags;

	spin_lock_irqsave(&lock, flags);
	if (changed) {
		if (test_bit(HCD_FLAG_HW_ACCESSIBLE, &hcd->flags)) {
			writel(old_val, imod_reg);
			pr_info("f75_imod: restored IMOD 0x%08x (%s), now 0x%08x\n", old_val, why, readl(imod_reg));
		} else {
			pr_info("f75_imod: controller suspended, its resume restores IMOD itself (%s)\n", why);
		}
		changed = false;
	}
	spin_unlock_irqrestore(&lock, flags);
}

static void restore_cb(struct timer_list *t)
{
	restore("time up");
}

static int __init f75_imod_init(void)
{
	struct usb_device *udev = NULL;
	void __iomem *regs;
	u32 cap, hcs1, rtsoff, iman, new_val;
	u16 ver;
	u8 caplen;
	unsigned long flags;

	if (secs < 1 || secs > 600 || imod_ns > 40000) {
		pr_err("f75_imod: secs must be 1..600 and imod_ns 0..40000\n");
		return -EINVAL;
	}
	usb_for_each_dev(&udev, find_kbd);
	if (!udev) {
		pr_err("f75_imod: keyboard %04x:%04x not found\n", vid, pid);
		return -ENODEV;
	}
	hcd = bus_to_hcd(udev->bus);
	if (hcd->primary_hcd)
		hcd = hcd->primary_hcd;		/* xHCI: the USB 2 and USB 3 roothubs share one register set */
	hcd = usb_get_hcd(hcd);
	usb_put_dev(udev);

	regs = hcd->regs;
	if (!regs || hcd->rsrc_len < 0x100 || !hcd->driver || strcmp(hcd->driver->description, "xhci-hcd") ||
	    !test_bit(HCD_FLAG_HW_ACCESSIBLE, &hcd->flags))
		goto refuse;
	cap = readl(regs);
	caplen = cap & 0xff;
	ver = cap >> 16;
	hcs1 = readl(regs + 0x04);
	rtsoff = readl(regs + 0x18) & ~0x1fu;
	pr_info("f75_imod: %s %s, CAPLENGTH 0x%02x HCIVERSION 0x%04x MaxIntrs %u RTSOFF 0x%x\n",
		dev_name(hcd->self.controller), hcd->product_desc, caplen, ver, (hcs1 >> 8) & 0x7ff, rtsoff);
	if (caplen < 0x20 || caplen > 0x80 || ver < 0x0096 || ver > 0x0120 || !((hcs1 >> 8) & 0x7ff) ||
	    rtsoff < caplen || rtsoff + 0x40 > hcd->rsrc_len)
		goto refuse;
	iman = readl(regs + rtsoff + 0x20);
	imod_reg = regs + rtsoff + 0x24;
	old_val = readl(imod_reg);
	pr_info("f75_imod: IR0 IMAN 0x%08x IMOD 0x%08x = %u ns moderation\n", iman, old_val, (old_val & 0xffff) * 250);
	if (!(iman & 2) || !(old_val & 0xffff) || (old_val & 0xffff) > 4000)
		goto refuse;
	if (dry) {
		pr_info("f75_imod: dry run, nothing written\n");
		return 0;
	}
	new_val = (old_val & 0xffff0000u) | (imod_ns / 250);
	spin_lock_irqsave(&lock, flags);
	writel(new_val, imod_reg);
	changed = true;
	spin_unlock_irqrestore(&lock, flags);
	pr_info("f75_imod: IMOD 0x%08x -> 0x%08x (%u ns), restored after %u s or on unload\n",
		old_val, readl(imod_reg), (new_val & 0xffff) * 250, secs);
	timer_setup(&restore_timer, restore_cb, 0);
	mod_timer(&restore_timer, jiffies + secs * HZ);
	return 0;

refuse:
	pr_err("f75_imod: controller registers look unexpected, nothing written\n");
	usb_put_hcd(hcd);
	return -ENODEV;
}

static void __exit f75_imod_exit(void)
{
	if (!dry)
		timer_delete_sync(&restore_timer);
	restore("unload");
	usb_put_hcd(hcd);
}

module_init(f75_imod_init);
module_exit(f75_imod_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Bounded xHCI interrupt moderation change for the AULA F75 test");
