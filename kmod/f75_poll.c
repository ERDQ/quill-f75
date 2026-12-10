// SPDX-License-Identifier: GPL-2.0
/*
 * f75_poll: poll the AULA F75 Max (0c45:800a, Quill or stock firmware) faster than 1 kHz on xHCI.
 *
 * The keyboard is USB full speed. Linux's xHCI driver turns a full-speed interrupt endpoint's bInterval
 * (in 1 ms frames) into the controller's Interval field, an exponent of 125 us microframes, through
 * xhci_microframes_to_exponent(udev, ep, bInterval * 8, min 3, max 10): never below 2^3 = 1 ms.
 * A kprobe on that function lowers it for this keyboard's key endpoints only: 2^exp microframes.
 * The xHCI spec allows 3..10 for full speed; going below it is up to the controller (works on Intel 600 series).
 *
 * xHCI's check_interval() then writes the endpoint's interval back into every URB, converted to frames for
 * full speed (e.g. 4 microframes / 8 = 0), and usb_submit_urb() refuses usbhid's resubmit with -EINVAL
 * ("can't resubmit intr, status -22"): a second kprobe on usb_submit_urb() puts this keyboard's interrupt
 * URBs back to interval 1 (frames). The real polling rate is the endpoint context's, not this number.
 *
 * v4: on load the keyboard is reset so the new interval applies at once; on unload it is reset again, so it is
 * back at 1 ms without replugging. oneshot=1 (default): disarms when a changed keyboard is unplugged;
 * oneshot=0: applies on every plug-in (for a permanent install).
 *
 *   sudo insmod f75_poll.ko [exp=2] [oneshot=1] [eps=0x81,0x82]
 *   sudo rmmod f75_poll
 */
#include <linux/module.h>
#include <linux/kprobes.h>
#include <linux/usb.h>

#ifndef CONFIG_X86_64
#error "f75_poll reads the probed functions' arguments from x86-64 registers"
#endif

#define F75_VID 0x0c45
#define F75_PID 0x800a
#define MAX_KB  4

static int exp = 2;                         /* 2^exp x 125 us: 3 = 1 kHz, 2 = 2 kHz, 1 = 4 kHz, 0 = 8 kHz */
module_param(exp, int, 0444);
MODULE_PARM_DESC(exp, "polling exponent: 2 = 500 us (2 kHz, default), 1 = 250 us (4 kHz), 0 = 125 us (8 kHz)");

static bool oneshot = true;
module_param(oneshot, bool, 0444);
MODULE_PARM_DESC(oneshot, "1 (default): stop after a changed keyboard is unplugged; 0: apply on every plug-in");

/* only the endpoints that carry key reports (0x81 boot keyboard, 0x82 NKRO / media): the others stay at 1 ms,
 * so the controller does not have to reserve a 64-byte slot every 125-250 us for five endpoints */
static int eps[8] = { 0x81, 0x82 };
static int n_eps = 2;
module_param_array(eps, int, &n_eps, 0444);
MODULE_PARM_DESC(eps, "endpoint addresses to speed up (default 0x81,0x82)");

static bool armed = true;
static struct usb_device *changed;          /* last connection changed (compared only, never used) */
static unsigned int hits;
static unsigned long fixes;

static bool is_f75(struct usb_device *udev)
{
	return le16_to_cpu(udev->descriptor.idVendor) == F75_VID &&
	       le16_to_cpu(udev->descriptor.idProduct) == F75_PID;
}

static bool wanted(u8 addr)
{
	int i;

	for (i = 0; i < n_eps; i++)
		if (eps[i] == addr)
			return true;
	return false;
}

/* xhci_microframes_to_exponent(udev, ep, desc_interval, min_exponent, max_exponent): rdi, rsi, rdx, rcx, r8 */
static int pre_interval(struct kprobe *p, struct pt_regs *regs)
{
	struct usb_device *udev = (struct usb_device *)regs->di;
	struct usb_host_endpoint *ep = (struct usb_host_endpoint *)regs->si;

	if (!READ_ONCE(armed) || !udev || !ep || udev->speed != USB_SPEED_FULL || !is_f75(udev))
		return 0;
	if (!usb_endpoint_xfer_int(&ep->desc) || regs->cx != 3 || regs->dx != 8 ||   /* full-speed int, bInterval 1 */
	    !wanted(ep->desc.bEndpointAddress))
		return 0;
	regs->dx = 1u << exp;
	regs->cx = exp;
	WRITE_ONCE(changed, udev);
	hits++;
	pr_info("f75_poll: ep %#04x -> %u us\n", ep->desc.bEndpointAddress, 125u << exp);
	return 0;
}

/* usb_submit_urb(urb, mem_flags): rdi. Interval 0 on an F75 interrupt URB only happens after our change. */
static int pre_submit(struct kprobe *p, struct pt_regs *regs)
{
	struct urb *urb = (struct urb *)regs->di;

	if (urb && urb->interval == 0 && urb->dev && usb_pipeint(urb->pipe) && is_f75(urb->dev)) {
		urb->interval = 1;
		fixes++;
	}
	return 0;
}

static struct kprobe kp_interval = { .symbol_name = "xhci_microframes_to_exponent", .pre_handler = pre_interval };
static struct kprobe kp_submit = { .symbol_name = "usb_submit_urb", .pre_handler = pre_submit };

static int usb_event(struct notifier_block *nb, unsigned long action, void *data)
{
	if (oneshot && action == USB_DEVICE_REMOVE && data && data == READ_ONCE(changed) && READ_ONCE(armed)) {
		WRITE_ONCE(armed, false);
		WRITE_ONCE(changed, NULL);
		pr_info("f75_poll: keyboard unplugged, disarmed (back to 1 ms; reload the module to use it again)\n");
	}
	return NOTIFY_OK;
}

static struct notifier_block nb = { .notifier_call = usb_event };

/* reset every F75 that is plugged in: its endpoints are set up again (with or without our change) */
struct kb_list { struct usb_device *d[MAX_KB]; int n; };

static int collect(struct usb_device *udev, void *data)
{
	struct kb_list *l = data;

	if (l->n < MAX_KB && udev->speed == USB_SPEED_FULL && is_f75(udev))
		l->d[l->n++] = usb_get_dev(udev);
	return 0;
}

static void reset_all(void)
{
	struct kb_list l = { .n = 0 };
	int i;

	usb_for_each_dev(&l, collect);
	for (i = 0; i < l.n; i++) {
		if (usb_lock_device_for_reset(l.d[i], NULL) == 0) {
			usb_reset_device(l.d[i]);
			usb_unlock_device(l.d[i]);
		}
		usb_put_dev(l.d[i]);
	}
}

static int __init f75_init(void)
{
	int r;

	if (exp < 0 || exp > 3) {
		pr_err("f75_poll: exp must be 0..3\n");
		return -EINVAL;
	}
	usb_register_notify(&nb);
	r = register_kprobe(&kp_submit);
	if (r)
		goto fail_submit;
	r = register_kprobe(&kp_interval);
	if (r)
		goto fail_interval;
	pr_info("f75_poll: %u us for %04x:%04x%s\n", 125u << exp, F75_VID, F75_PID,
		oneshot ? " until it is unplugged" : "");
	reset_all();                            /* a keyboard that is already plugged in gets it now */
	return 0;

fail_interval:
	unregister_kprobe(&kp_submit);
fail_submit:
	usb_unregister_notify(&nb);
	pr_err("f75_poll: kprobe failed: %d (kernel without these symbols?)\n", r);
	return r;
}

static void __exit f75_exit(void)
{
	unregister_kprobe(&kp_interval);        /* from here on endpoints are set up at the normal 1 ms */
	if (READ_ONCE(changed))
		reset_all();                    /* back to 1 ms now, while the URB fix is still there */
	unregister_kprobe(&kp_submit);
	usb_unregister_notify(&nb);
	pr_info("f75_poll: unloaded after %u endpoint(s), %lu urb fixes\n", hits, fixes);
}

module_init(f75_init);
module_exit(f75_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Faster than 1 kHz polling for the AULA F75 Max on xHCI");
