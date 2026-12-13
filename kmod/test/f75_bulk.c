// SPDX-License-Identifier: GPL-2.0
/*
 * f75_bulk: TEST ONLY. Does an xHCI bulk endpoint get served faster than the 125 us floor of interrupt endpoints?
 *
 * Interrupt endpoints are polled once per service interval, and xHCI's shortest interval is one 125 us
 * microframe: that is the 8 kHz ceiling. Bulk endpoints have no interval: the controller keeps asking while
 * a transfer is queued and the bus is free. On the wire a full-speed interrupt IN and a bulk IN are the same
 * token / data / handshake, so the keyboard does not need to know.
 *
 * While xhci_add_endpoint() sets up the chosen endpoint of this keyboard (default 0x84, interface 2, 64 bytes),
 * this module shows it to the xHCI driver as bulk, so the controller gets a bulk endpoint context and ring;
 * right after, the descriptor is put back to interrupt, so usbcore and usbhid keep using it as before.
 * xhci_queue_intr_tx() only checks the interval and then queues the URB like a bulk one. Its interval check
 * writes 0 into the URB (bulk context has interval 0), so a second kprobe puts usbhid's URB back to 1, as
 * f75_poll does.
 *
 * On load and unload the keyboard is reset so the endpoints are set up again. Nothing is written to the
 * keyboard. With firmware v105g's probe (04 DE C3) the keyboard re-arms the endpoint after every ACK,
 * so its ACK count per second shows how often the controller asks.
 *
 *   sudo insmod f75_bulk.ko [eps=0x84]
 *   sudo rmmod f75_bulk
 */
#include <linux/module.h>
#include <linux/kprobes.h>
#include <linux/usb.h>

#ifndef CONFIG_X86_64
#error "f75_bulk reads the probed functions' arguments from x86-64 registers"
#endif

#define F75_VID 0x0c45
#define F75_PID 0x800a
#define MAX_KB  4

static int eps[4] = { 0x84 };
static int n_eps = 1;
module_param_array(eps, int, &n_eps, 0444);
MODULE_PARM_DESC(eps, "IN endpoint addresses to set up as bulk on the controller (default 0x84)");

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

struct add_data { struct usb_host_endpoint *ep; };

/* xhci_add_endpoint(hcd, udev, ep): rdi, rsi, rdx */
static int add_entry(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct add_data *d = (struct add_data *)ri->data;
	struct usb_device *udev = (struct usb_device *)regs->si;
	struct usb_host_endpoint *ep = (struct usb_host_endpoint *)regs->dx;

	d->ep = NULL;
	if (!udev || !ep || udev->speed != USB_SPEED_FULL || !is_f75(udev))
		return 0;
	if (!usb_endpoint_is_int_in(&ep->desc) || !wanted(ep->desc.bEndpointAddress))
		return 0;
	ep->desc.bmAttributes = (ep->desc.bmAttributes & ~USB_ENDPOINT_XFERTYPE_MASK) | USB_ENDPOINT_XFER_BULK;
	d->ep = ep;
	return 0;
}

static int add_return(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct add_data *d = (struct add_data *)ri->data;

	if (!d->ep)
		return 0;
	d->ep->desc.bmAttributes = (d->ep->desc.bmAttributes & ~USB_ENDPOINT_XFERTYPE_MASK) | USB_ENDPOINT_XFER_INT;
	hits++;
	pr_info("f75_bulk: ep %#04x set up as bulk on the controller (add_endpoint returned %ld)\n",
		d->ep->desc.bEndpointAddress, (long)regs_return_value(regs));
	return 0;
}

static struct kretprobe krp_add = {
	.kp.symbol_name = "xhci_add_endpoint",
	.entry_handler = add_entry,
	.handler = add_return,
	.data_size = sizeof(struct add_data),
	.maxactive = 8,
};

/* usb_submit_urb(urb, mem_flags): rdi. Interval 0 on an interrupt URB of the chosen endpoint only happens
 * after xhci_queue_intr_tx() compared it with the bulk context. */
static int pre_submit(struct kprobe *p, struct pt_regs *regs)
{
	struct urb *urb = (struct urb *)regs->di;

	if (urb && urb->interval == 0 && urb->dev && usb_pipeint(urb->pipe) && usb_pipein(urb->pipe) &&
	    is_f75(urb->dev) && wanted(USB_DIR_IN | usb_pipeendpoint(urb->pipe))) {
		urb->interval = 1;
		fixes++;
	}
	return 0;
}

static struct kprobe kp_submit = { .symbol_name = "usb_submit_urb", .pre_handler = pre_submit };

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

static int __init f75b_init(void)
{
	int r;

	r = register_kprobe(&kp_submit);
	if (r)
		goto fail;
	r = register_kretprobe(&krp_add);
	if (r) {
		unregister_kprobe(&kp_submit);
		goto fail;
	}
	pr_info("f75_bulk: test loaded, resetting the keyboard\n");
	reset_all();
	return 0;
fail:
	pr_err("f75_bulk: probe failed: %d\n", r);
	return r;
}

static void __exit f75b_exit(void)
{
	unregister_kretprobe(&krp_add);         /* from here on the endpoint is set up as interrupt again */
	if (hits)
		reset_all();
	unregister_kprobe(&kp_submit);
	pr_info("f75_bulk: unloaded after %u endpoint(s), %lu urb fixes\n", hits, fixes);
}

module_init(f75b_init);
module_exit(f75b_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Test: serve an AULA F75 Max interrupt endpoint as bulk on xHCI");
