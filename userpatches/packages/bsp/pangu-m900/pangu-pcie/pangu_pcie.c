// SPDX-License-Identifier: GPL-2.0
/*
 * HiSilicon Pangu M900 PCIe1 (ASM1184e switch) late-link rescan & bridge window fixup
 *
 * Root causes addressed on 5.4.18-hw19-pangu:
 * 1. pcie1 DT sets perst-time=10ms, wait-access=0ms while Root Port [19e5:3f99] lacks
 *    CRS Software Visibility (CRSVisible-) and ASM1184e lacks HotPlug+. Slow-initializing
 *    endpoints (e.g. Mellanox ConnectX-3 booting firmware from SPI flash) link up after
 *    the initial boot scan and are missed.
 * 2. Initial boot scan shrinks 0001:00:00.0 and 0001:01:00.0 bridge windows to 1 MB
 *    non-prefetchable MEM with prefetchable MEM disabled, blocking later BAR assignment.
 * 3. On 5.4 rescan, already-enabled pcieport downstream bridges skip pci_setup_bridge()
 *    (leaving Mem- in PCI_COMMAND) and skip pcie_bus_configure_settings() (leaving
 *    endpoint MPS=128 vs bridge MPS=256 under pci=pcie_bus_perf, causing Malformed TLP).
 */

#define pr_fmt(fmt) "pangu_pcie: " fmt

#include <linux/delay.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pci.h>

static bool enable = true;
module_param(enable, bool, 0444);
MODULE_PARM_DESC(enable, "Enable PCIe1 ASM1184e bridge window expansion and late-link rescan (default=1)");

static unsigned int mem_mb = 60;
module_param(mem_mb, uint, 0444);
MODULE_PARM_DESC(mem_mb, "32-bit non-prefetchable bridge window size in MB (default=60)");

static unsigned int pref_mb = 1024;
module_param(pref_mb, uint, 0444);
MODULE_PARM_DESC(pref_mb, "64-bit prefetchable bridge window size in MB (default=1024)");

static unsigned int settle_ms = 0;
module_param(settle_ms, uint, 0444);
MODULE_PARM_DESC(settle_ms, "Extra settle delay in ms before checking downstream links (default=0)");

static void pangu_prog_bridge_hw(struct pci_dev *br)
{
	struct resource *io_res   = &br->resource[PCI_BRIDGE_RESOURCES + 0];
	struct resource *mem_res  = &br->resource[PCI_BRIDGE_RESOURCES + 1];
	struct resource *pref_res = &br->resource[PCI_BRIDGE_RESOURCES + 2];
	u16 cmd;

	if (io_res->parent && resource_size(io_res) > 0) {
		pci_write_config_byte(br, PCI_IO_BASE,
				      ((io_res->start >> 8) & 0xf0) | PCI_IO_RANGE_TYPE_32);
		pci_write_config_byte(br, PCI_IO_LIMIT,
				      ((io_res->end >> 8) & 0xf0) | PCI_IO_RANGE_TYPE_32);
		pci_write_config_word(br, PCI_IO_BASE_UPPER16, io_res->start >> 16);
		pci_write_config_word(br, PCI_IO_LIMIT_UPPER16, io_res->end >> 16);
	}

	if (mem_res->parent && resource_size(mem_res) > 0) {
		pci_write_config_word(br, PCI_MEMORY_BASE,
				      (lower_32_bits(mem_res->start) >> 16) & 0xfff0);
		pci_write_config_word(br, PCI_MEMORY_LIMIT,
				      (lower_32_bits(mem_res->end) >> 16) & 0xfff0);
	} else {
		pci_write_config_word(br, PCI_MEMORY_BASE, 0xfff0);
		pci_write_config_word(br, PCI_MEMORY_LIMIT, 0x0000);
	}

	if (pref_res->parent && resource_size(pref_res) > 0) {
		pci_write_config_dword(br, PCI_PREF_BASE_UPPER32,
				       upper_32_bits(pref_res->start));
		pci_write_config_dword(br, PCI_PREF_LIMIT_UPPER32,
				       upper_32_bits(pref_res->end));
		pci_write_config_word(br, PCI_PREF_MEMORY_BASE,
				      ((lower_32_bits(pref_res->start) >> 16) & 0xfff0) |
				      PCI_PREF_RANGE_TYPE_64);
		pci_write_config_word(br, PCI_PREF_MEMORY_LIMIT,
				      ((lower_32_bits(pref_res->end) >> 16) & 0xfff0) |
				      PCI_PREF_RANGE_TYPE_64);
	} else {
		pci_write_config_dword(br, PCI_PREF_BASE_UPPER32, 0);
		pci_write_config_dword(br, PCI_PREF_LIMIT_UPPER32, 0);
		pci_write_config_word(br, PCI_PREF_MEMORY_BASE, 0xfff0);
		pci_write_config_word(br, PCI_PREF_MEMORY_LIMIT, 0x0000);
	}

	pci_read_config_word(br, PCI_COMMAND, &cmd);
	cmd |= PCI_COMMAND_MASTER;
	if ((mem_res->parent && resource_size(mem_res) > 0) ||
	    (pref_res->parent && resource_size(pref_res) > 0))
		cmd |= PCI_COMMAND_MEMORY;
	if (io_res->parent && resource_size(io_res) > 0)
		cmd |= PCI_COMMAND_IO;
	pci_write_config_word(br, PCI_COMMAND, cmd);
}

static void pangu_wait_downstream_training(struct pci_bus *sw_bus)
{
	struct pci_dev *dp;
	int wait_loops = 50; /* up to 1000 ms */

	while (wait_loops-- > 0) {
		bool training = false;

		list_for_each_entry(dp, &sw_bus->devices, bus_list) {
			u16 lnksta = 0;

			if (!pci_is_pcie(dp))
				continue;
			pcie_capability_read_word(dp, PCI_EXP_LNKSTA, &lnksta);
			if (lnksta & PCI_EXP_LNKSTA_LT) {
				training = true;
				break;
			}
		}
		if (!training)
			break;
		msleep(20);
	}
}

static int pangu_expand_upstream_windows(struct pci_dev *rp, struct pci_dev *up)
{
	struct resource *root_mem = NULL, *root_pref = NULL, *r;
	struct resource *rp_mem = &rp->resource[PCI_BRIDGE_RESOURCES + 1];
	struct resource *up_mem = &up->resource[PCI_BRIDGE_RESOURCES + 1];
	struct resource *rp_pref = &rp->resource[PCI_BRIDGE_RESOURCES + 2];
	struct resource *up_pref = &up->resource[PCI_BRIDGE_RESOURCES + 2];
	int i, ret;

	pci_bus_for_each_resource(rp->bus, r, i) {
		if (!r || !(r->flags & IORESOURCE_MEM))
			continue;
		if (r->flags & IORESOURCE_PREFETCH)
			root_pref = r;
		else
			root_mem = r;
	}

	if (root_mem && rp_mem->parent && up_mem->parent) {
		resource_size_t max_sz = (root_mem->end - rp_mem->start + 1) & ~(SZ_1M - 1);
		resource_size_t target_sz = min_t(resource_size_t,
						  (resource_size_t)mem_mb * SZ_1M, max_sz);

		if (target_sz > resource_size(rp_mem)) {
			ret = adjust_resource(rp_mem, rp_mem->start, target_sz);
			if (ret)
				pr_warn("adjust %s MEM to %pa failed (%d)\n",
					pci_name(rp), &target_sz, ret);
		}
		if (target_sz > resource_size(up_mem) && target_sz <= resource_size(rp_mem)) {
			ret = adjust_resource(up_mem, up_mem->start, target_sz);
			if (ret)
				pr_warn("adjust %s MEM to %pa failed (%d)\n",
					pci_name(up), &target_sz, ret);
		}
	}

	if (root_pref) {
		resource_size_t max_pref = resource_size(root_pref) & ~(SZ_1M - 1);
		resource_size_t target_pref = min_t(resource_size_t,
						    (resource_size_t)pref_mb * SZ_1M, max_pref);

		if (!rp_pref->parent && target_pref >= SZ_1M) {
			rp_pref->name  = pci_name(rp);
			rp_pref->start = root_pref->start;
			rp_pref->end   = root_pref->start + target_pref - 1;
			rp_pref->flags = IORESOURCE_MEM | IORESOURCE_PREFETCH | IORESOURCE_MEM_64;
			ret = request_resource(root_pref, rp_pref);
			if (ret) {
				pr_warn("request %s PREF %pR failed (%d)\n",
					pci_name(rp), rp_pref, ret);
				rp_pref->flags = 0;
			}
		} else if (rp_pref->parent && target_pref > resource_size(rp_pref)) {
			adjust_resource(rp_pref, rp_pref->start, target_pref);
		}

		if (rp_pref->parent && !up_pref->parent) {
			up_pref->name  = pci_name(up);
			up_pref->start = rp_pref->start;
			up_pref->end   = rp_pref->end;
			up_pref->flags = IORESOURCE_MEM | IORESOURCE_PREFETCH | IORESOURCE_MEM_64;
			ret = request_resource(rp_pref, up_pref);
			if (ret) {
				pr_warn("request %s PREF %pR failed (%d)\n",
					pci_name(up), up_pref, ret);
				up_pref->flags = 0;
			}
		} else if (rp_pref->parent && up_pref->parent &&
			   resource_size(rp_pref) > resource_size(up_pref)) {
			adjust_resource(up_pref, up_pref->start, resource_size(rp_pref));
		}
	}

	pangu_prog_bridge_hw(rp);
	pangu_prog_bridge_hw(up);
	return 0;
}

static int __init pangu_pcie_init(void)
{
	struct pci_dev *rp, *up, *dp;
	u32 empty_mask = 0;
	int missed = 0;

	if (!enable) {
		pr_info("disabled via module parameter\n");
		return 0;
	}

	if (settle_ms > 0)
		msleep(min(settle_ms, 5000U));

	rp = pci_get_domain_bus_and_slot(1, 0, PCI_DEVFN(0, 0));
	up = pci_get_domain_bus_and_slot(1, 1, PCI_DEVFN(0, 0));
	if (!rp || !up || !rp->subordinate || !up->subordinate) {
		pr_info("PCIe1 switch hierarchy not present, skipping\n");
		goto out_put;
	}

	pangu_wait_downstream_training(up->subordinate);

	pci_lock_rescan_remove();

	pangu_expand_upstream_windows(rp, up);

	list_for_each_entry(dp, &up->subordinate->devices, bus_list) {
		u16 lnksta = 0;

		if (!pci_is_bridge(dp) || !dp->subordinate || !pci_is_pcie(dp))
			continue;
		pcie_capability_read_word(dp, PCI_EXP_LNKSTA, &lnksta);
		if ((lnksta & PCI_EXP_LNKSTA_DLLLA) &&
		    list_empty(&dp->subordinate->devices)) {
			pr_info("downstream port %s has active link (LnkSta=0x%04x) but empty bus %02x\n",
				pci_name(dp), lnksta, dp->subordinate->number);
			if (PCI_SLOT(dp->devfn) < 32)
				empty_mask |= BIT(PCI_SLOT(dp->devfn));
			missed++;
		}
	}

	if (missed > 0) {
		pci_scan_child_bus(rp->bus);
		pci_assign_unassigned_bus_resources(rp->bus);

		list_for_each_entry(dp, &up->subordinate->devices, bus_list) {
			if (!pci_is_bridge(dp) || !dp->subordinate)
				continue;
			if ((PCI_SLOT(dp->devfn) < 32) &&
			    (empty_mask & BIT(PCI_SLOT(dp->devfn))) &&
			    !list_empty(&dp->subordinate->devices)) {
				pangu_prog_bridge_hw(dp);
				pcie_bus_configure_settings(dp->subordinate);
				pr_info("enabled bridge %s windows: MEM %pR, PREF %pR\n",
					pci_name(dp),
					&dp->resource[PCI_BRIDGE_RESOURCES + 1],
					&dp->resource[PCI_BRIDGE_RESOURCES + 2]);
			}
		}

		
		pci_bus_add_devices(rp->bus);
		pr_info("rescanned %d late-linking downstream slot(s) cleanly\n", missed);
	} else {
		pr_info("bridge windows ready (MEM %pR, PREF %pR); all active slots enumerated\n",
			&up->resource[PCI_BRIDGE_RESOURCES + 1],
			&up->resource[PCI_BRIDGE_RESOURCES + 2]);
	}

	pci_unlock_rescan_remove();

out_put:
	pci_dev_put(up);
	pci_dev_put(rp);
	return 0;
}

static void __exit pangu_pcie_exit(void)
{
}

module_init(pangu_pcie_init);
module_exit(pangu_pcie_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Pangu M900 BSP");
MODULE_DESCRIPTION("HiSilicon Pangu M900 PCIe1 ASM1184e late-link rescan and bridge window fixup");
