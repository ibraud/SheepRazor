/*
 *  dbdma_channel.cpp - a DBDMA output channel's registers and command interpreter (see dbdma_channel.h)
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include <string.h>

#include "dbdma_channel.h"

// The registers and the command list are little-endian
static inline uint32_t le32(const uint8_t *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}

static void log_nothing(const char *, ...)
{
}

DbdmaChannel::DbdmaChannel() : mem(NULL), regs(NULL), log(log_nothing)
{
	memset(&counts, 0, sizeof(counts));
	reset();
}

void DbdmaChannel::attach(DbdmaMemory *mem_, uint8_t *regs_, LogFn log_)
{
	mem = mem_;
	regs = regs_;
	log = log_ ? log_ : log_nothing;
}

void DbdmaChannel::reset(void)
{
	status = 0;
	pc = done = ptr_shown = 0;
	idle = false;
}

void DbdmaChannel::show_status(void)
{
	put_le32(regs + DB_STATUS, status);
}

bool DbdmaChannel::take_control(uint8_t *regs, uint32_t &v)
{
	uint32_t *reg = (uint32_t *)(regs + DB_CONTROL);
	uint32_t raw = __atomic_load_n(reg, __ATOMIC_SEQ_CST);
	if (raw == 0)
		return false;
	if (!__atomic_compare_exchange_n(reg, &raw, 0, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
		return false;						// written again meanwhile: next time
	v = le32((const uint8_t *)&raw);
	return true;
}

DbdmaChannel::Event DbdmaChannel::control(uint32_t v)
{
	const uint32_t mask = v >> 16, value = v & 0xffff;
	const uint32_t writable = DB_RUN | DB_PAUSE | DB_FLUSH | DB_WAKE | 0xff;
	const uint32_t old = status;
	Event event = NOTHING;
	status = (status & ~(mask & writable)) | (value & mask & writable);
	if (mask & DB_DEAD & ~value)
		status &= ~DB_DEAD;
	status &= ~DB_FLUSH;					// done at once: nothing is held back
	if ((mask & DB_RUN) && (value & DB_RUN)) {
		// Run: from the command pointer the guest wrote. Also when the
		// channel was running: then we missed the stop that came before.
		pc = le32(regs + DB_CMDPTR);
		ptr_shown = pc;
		done = 0;
		idle = false;
		status &= ~(DB_DEAD | DB_BT | DB_WAKE);
		counts.starts++;
		event = STARTED;
	} else if ((mask & DB_RUN) && (old & DB_RUN)) {
		status &= ~(DB_DEAD | DB_BT | DB_WAKE | DB_ACTIVE);
		idle = false;
		counts.stops++;
		event = STOPPED;
	}
	if (status & DB_WAKE) {
		idle = false;						// look at the command again
		status &= ~DB_WAKE;
	}
	if ((status & DB_RUN) && !(status & (DB_PAUSE | DB_DEAD)) && !idle)
		status |= DB_ACTIVE;
	else
		status &= ~DB_ACTIVE;
	show_status();
	return event;
}

void DbdmaChannel::dead(const char *what, uint32_t a)
{
	counts.faults++;
	status = (status | DB_DEAD) & ~DB_ACTIVE;
	show_status();
	log("dead: %s %08x, command at %08x\n", what, a, pc);
}

// i and b of a command: never, when the status bits match the select
// register, when they do not, always
bool DbdmaChannel::condition(int how, uint32_t select_reg) const
{
	if (how == 0)
		return false;
	if (how == 3)
		return true;
	const uint32_t sel = le32(regs + select_reg);
	const bool match = ((status ^ sel) & (sel >> 16) & 0xff) == 0;
	return how == 1 ? match : !match;
}

// OUTPUT_MORE and OUTPUT_LAST: the command's samples, as many as fit.
// False when the command is not finished: the rest next time, or never.
bool DbdmaChannel::output(const Command &c, uint8_t *cmd, uint8_t *out, int max, int &produced)
{
	const uint8_t *src = mem->data(c.addr, c.count);
	if (src == NULL) {
		dead("no samples at", c.addr);
		return false;
	}
	int n = c.count - done;
	if (n > max - produced)
		n = max - produced;
	memcpy(out + produced, src + done, n);
	produced += n;
	done += n;
	counts.bytes += n;
	if (done < c.count)
		return false;
	counts.buffers++;
	put_le32(cmd + 12, status << 16);		// xferStatus, and nothing left
	return true;
}

// STORE_QUAD and LOAD_QUAD. The low 3 bits of the count: 4, 2 or 1 bytes
// between the command's data word and the address. False if nothing is there.
bool DbdmaChannel::quad(const Command &c, uint8_t *cmd)
{
	const uint32_t len = (c.count & 4) ? 4 : (c.count & 2) ? 2 : 1;
	uint8_t *p = mem->data(c.addr, len);
	if (p == NULL) {
		dead("no quad at", c.addr);
		return false;
	}
	if (c.op == DB_STORE_QUAD)
		memcpy(p, cmd + 8, len);
	else
		memcpy(cmd + 8, p, len);
	put_le32(cmd + 12, status << 16);
	return true;
}

// STOP: the channel stays at this command until it is woken or run again
void DbdmaChannel::stop_command(void)
{
	idle = true;
	status &= ~DB_ACTIVE;
	show_status();
	counts.stop_cmds++;
	log("STOP command at %08x\n", pc);
}

// The command pointer register follows, unless the guest has written
// there since (it does so only with the channel stopped)
void DbdmaChannel::show_command_pointer(void)
{
	uint32_t *reg = (uint32_t *)(regs + DB_CMDPTR);
	uint32_t was, now;
	put_le32((uint8_t *)&was, ptr_shown);
	put_le32((uint8_t *)&now, pc);
	if (__atomic_compare_exchange_n(reg, &was, now, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
		ptr_shown = pc;
}

// A command is finished: its interrupt, and the next command, by its
// branch or the one that follows
void DbdmaChannel::next_command(const Command &c, bool branches, bool &irq)
{
	counts.commands++;
	done = 0;
	if (condition(c.how_irq, DB_INT_SELECT))
		irq = true;
	if (branches && condition(c.how_branch, DB_BRANCH_SELECT)) {
		pc = c.dep;
		if (!(status & DB_BT)) {
			status |= DB_BT;
			show_status();
		}
	} else
		pc += 16;
	show_command_pointer();
}

int DbdmaChannel::run(uint8_t *out, int max, bool &irq)
{
	int produced = 0;
	irq = false;
	for (int budget = 4096; budget > 0 && (status & DB_ACTIVE) && produced < max; budget--) {
		uint8_t *cmd = mem->ram(pc, 16);
		if (cmd == NULL) {
			dead("no command at", pc);
			break;
		}
		const uint32_t w = le32(cmd);
		const Command c = {(int)(w >> 28), (int)((w >> 20) & 3), (int)((w >> 18) & 3), w & 0xffff, le32(cmd + 4), le32(cmd + 8)};
		if (irq && c.op <= DB_INPUT_LAST)
			break;							// the handler first
		bool branches = true;
		switch (c.op) {
			case DB_OUTPUT_MORE:
			case DB_OUTPUT_LAST:
				if (!output(c, cmd, out, max, produced))
					return produced;
				break;
			case DB_INPUT_MORE:
			case DB_INPUT_LAST:
				put_le32(cmd + 12, (status << 16) | c.count);	// nothing came in
				break;
			case DB_STORE_QUAD:
			case DB_LOAD_QUAD:
				if (!quad(c, cmd))
					return produced;
				branches = false;			// their third word is data
				break;
			case DB_NOP:
				break;
			case DB_STOP:
				stop_command();
				return produced;
		}
		next_command(c, branches, irq);
	}
	return produced;
}
