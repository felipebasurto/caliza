// SPDX-FileCopyrightText: 2026 Caliza contributors
// SPDX-License-Identifier: GPL-3.0+

#include "SPU2/defs.h"
#include "MemoryTypes.h"
#include "IopHw.h"

#include <chrono>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

s16 spu2regs[0x010000 / sizeof(s16)];
s16 _spu2mem[0x200000 / sizeof(s16)];

V_CoreDebug DebugCores[2];
V_Core Cores[2];
V_SPDIF Spdif;

u16 OutPos;
u16 InputPos;
u32 Cycles;
int PlayMode;

StereoOut32 (*ReverbUpsample)(V_Core& core);
s32 (*ReverbDownsample)(V_Core& core, bool right);
void (*spu2Mix)();

alignas(4096) u8 iopHw[Ps2MemSize::IopHardware];
IopVM_MemoryAllocMess* iopMem = nullptr;
uptr* psxMemWLUT = nullptr;
const uptr* psxMemRLUT = nullptr;

const StereoOut32 StereoOut32::Empty(0, 0);
V_VolumeLR V_VolumeLR::Max(0x7FFF);
V_VolumeSlideLR V_VolumeSlideLR::Max(0x3FFF, 0x7FFF);

static u32 g_irq_calls[2];
static u32 g_dma_irq_calls[2];
static u32 g_iop_irq_calls;
static bool g_dma_irq_pending[2];
static uint64_t g_output_hash;
static uint64_t g_event_hash;
static bool g_capture_output;

static constexpr uint64_t FNV_OFFSET = 14695981039346656037ull;
static constexpr uint64_t FNV_PRIME = 1099511628211ull;

static inline void hash_byte(uint64_t& h, uint8_t v)
{
	h ^= v;
	h *= FNV_PRIME;
}

static inline void hash_u32(uint64_t& h, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		hash_byte(h, uint8_t(v >> (i * 8)));
}

static inline void hash_u16(uint64_t& h, uint16_t v)
{
	hash_byte(h, uint8_t(v));
	hash_byte(h, uint8_t(v >> 8));
}

static inline void hash_s32(uint64_t& h, int32_t v)
{
	hash_u32(h, uint32_t(v));
}

static inline void hash_s16(uint64_t& h, int16_t v)
{
	hash_u16(h, uint16_t(v));
}

static inline void hash_bytes(uint64_t& h, const void* data, size_t size)
{
	const uint8_t* p = static_cast<const uint8_t*>(data);
	for (size_t i = 0; i < size; i++)
		hash_byte(h, p[i]);
}

static inline void hash_irq_event(uint8_t type, int core)
{
	hash_byte(g_event_hash, type);
	hash_byte(g_event_hash, uint8_t(core));
	hash_u32(g_event_hash, Cycles);
	hash_u16(g_event_hash, OutPos);
	hash_u16(g_event_hash, InputPos);
	hash_u16(g_event_hash, Spdif.Info);
	hash_u32(g_event_hash, core ? HW_DMA7_MADR : HW_DMA4_MADR);
	hash_u32(g_event_hash, core ? HW_DMA7_CHCR : HW_DMA4_CHCR);
}

void spu2Output(StereoOut32 out)
{
	if (g_capture_output)
	{
		hash_s32(g_output_hash, out.Left);
		hash_s32(g_output_hash, out.Right);
	}
}

void spu2Irq()
{
	g_iop_irq_calls++;
}

static void dma_irq(int core)
{
	g_dma_irq_calls[core]++;
	hash_irq_event(2, core);

	V_Core& thiscore = Cores[core];
	if (thiscore.DmaMode)
		thiscore.Regs.STATX |= 0x80;
	thiscore.Regs.STATX &= ~0x400;
	thiscore.TSA = thiscore.ActiveTSA;

	u32& chcr = core ? HW_DMA7_CHCR : HW_DMA4_CHCR;
	if (chcr & 0x01000000)
		chcr &= ~0x01000000;
}

void spu2DMA4Irq()
{
	dma_irq(0);
}

void spu2DMA7Irq()
{
	dma_irq(1);
}

namespace SPU2
{
bool IsRunningPSXMode()
{
	return false;
}
} // namespace SPU2

void SetIrqCall(int core)
{
	core &= 1;
	if (!(Spdif.Info & (4 << core)) && Cores[core].IRQEnable)
	{
		Spdif.Info |= (4 << core);
		g_irq_calls[core]++;
		hash_irq_event(1, core);
		spu2Irq();
	}
}

void SetIrqCallDMA(int core)
{
	g_dma_irq_pending[core & 1] = true;
}

void V_Core::AutoDMAReadBuffer(int)
{
	std::fprintf(stderr, "spu2mix_harness: AutoDMAReadBuffer reached; scenario precondition violated\n");
	std::abort();
}

s16* GetMemPtr(u32 addr)
{
	return _spu2mem + addr;
}

s16 spu2M_Read(u32 addr)
{
	return *GetMemPtr(addr & 0xfffff);
}

void spu2M_Write(u32 addr, s16 value)
{
	addr &= 0xfffff;
	if (addr >= SPU2_DYN_MEMLINE)
		pcm_cache_data[addr / pcm_WordsPerBlock].Validated = false;
	*GetMemPtr(addr) = value;
}

void spu2M_Write(u32 addr, u16 value)
{
	spu2M_Write(addr, s16(value));
}

void V_Voice::Start()
{
	if (StartA & 7)
		StartA = (StartA + 0xFFFF8) + 0x8;

	ADSR.Attack();
	LoopMode = 0;
	SP = 0;
	LoopFlags = 0;
	NextA = StartA | 1;
	Prev1 = 0;
	Prev2 = 0;
	SBuffer = nullptr;
	DecPosRead = 0;
	DecPosWrite = 0;
}

void V_Voice::Stop()
{
	ADSR.Value = 0;
	ADSR.Phase = V_ADSR::PHASE_STOPPED;
}

void V_Core::Init(int index)
{
	Mute = false;
	DMABits = 0;
	NoiseClk = 0;
	NoiseCnt = 0;
	NoiseOut = 0;
	AutoDMACtrl = 0;
	InputDataLeft = 0;
	InputPosWrite = 0x100;
	InputDataProgress = 0;
	InputDataTransferred = 0;
	LastEffect.Left = 0;
	LastEffect.Right = 0;
	CoreEnabled = 0;
	AttrBit0 = 0;
	DmaMode = 0;
	DMAPtr = nullptr;
	PendingKeyOn = 0;
	PendingKeyOff = 0;
	OutPos = 0;

	psxSoundDataTransferControl = 0;
	psxSPUSTAT = 0;

	const int c = Index = index;

	Regs.STATX = 0;
	Regs.ATTR = 0;
	ExtVol = V_VolumeLR::Max;
	InpVol = V_VolumeLR::Max;
	FxVol = V_VolumeLR(0);

	MasterVol = V_VolumeSlideLR(0, 0);

	memset(&DryGate, -1, sizeof(DryGate));
	memset(&WetGate, -1, sizeof(WetGate));
	DryGate.ExtL = 0;
	DryGate.ExtR = 0;
	if (!c)
	{
		WetGate.ExtL = 0;
		WetGate.ExtR = 0;
	}

	Regs.MMIX = c ? 0xFFC : 0xFF0;
	Regs.VMIXL = 0xFFFFFF;
	Regs.VMIXR = 0xFFFFFF;
	Regs.VMIXEL = 0xFFFFFF;
	Regs.VMIXER = 0xFFFFFF;
	EffectsStartA = c ? 0xFFFF8 : 0xEFFF8;
	EffectsEndA = c ? 0xFFFFF : 0xEFFFF;

	FxEnable = false;
	IRQA = 0x800;
	IRQEnable = false;

	for (uint v = 0; v < NumVoices; ++v)
	{
		VoiceGates[v].DryL = -1;
		VoiceGates[v].DryR = -1;
		VoiceGates[v].WetL = -1;
		VoiceGates[v].WetR = -1;

		Voices[v].Volume = V_VolumeSlideLR(0, 0);
		Voices[v].ADSR.Counter = 0;
		Voices[v].ADSR.Value = 0;
		Voices[v].ADSR.Phase = 0;
		Voices[v].Pitch = 0x3FFF;
		Voices[v].NextA = 0x2801;
		Voices[v].StartA = 0x2800;
		Voices[v].LoopStartA = 0x2800;
		memset(Voices[v].DecodeFifo, 0, sizeof(Voices[v].DecodeFifo));
		Voices[v].DecPosRead = 0;
		Voices[v].DecPosWrite = 0;
	}

	DMAICounter = 0;
	AdmaInProgress = false;
	Regs.STATX = 0x80;
	Regs.ENDX = 0xffffff;
	RevbSampleBufPos = 0;
	memset(RevbDownBuf, 0, sizeof(RevbDownBuf));
	memset(RevbUpBuf, 0, sizeof(RevbUpBuf));
}

struct Rng
{
	uint64_t s;
	explicit Rng(uint64_t seed) : s(seed) {}
	uint32_t next()
	{
		s ^= s << 13;
		s ^= s >> 7;
		s ^= s << 17;
		return uint32_t(s >> 16);
	}
	uint32_t range(uint32_t n) { return n ? next() % n : 0; }
};

struct Scenario
{
	const char* name;
	uint32_t seed;
	int samples;
	bool reverb;
	bool input_dma_progress;
	bool irq;
	int active0;
	int active1;
	int playmode;
	u32 irqa0;
	u32 irqa1;
};

static void write_adpcm_block(Rng& rng, u32 addr, int shift, int pred, int flags)
{
	spu2M_Write(addr, s16(((flags & 0xff) << 8) | ((pred & 0xf) << 4) | (shift & 0xf)));
	for (int i = 1; i < pcm_WordsPerBlock; i++)
		spu2M_Write(addr + i, s16(rng.next() & 0xffff));
}

static void setup_scenario(const Scenario& sc)
{
	std::memset(spu2regs, 0, sizeof(spu2regs));
	std::memset(_spu2mem, 0, sizeof(_spu2mem));
	std::memset(pcm_cache_data, 0, sizeof(PcmCacheEntry) * pcm_BlockCount);
	std::memset(iopHw, 0, Ps2MemSize::IopHardware);
	std::memset(&Spdif, 0, sizeof(Spdif));
	std::memset(&DebugCores, 0, sizeof(DebugCores));
	for (int c = 0; c < 2; c++)
	{
		std::memset(&Cores[c], 0, sizeof(V_Core));
		Cores[c].Init(c);
	}

	OutPos = 0;
	InputPos = 0;
	Cycles = 0;
	PlayMode = sc.playmode;
	g_irq_calls[0] = g_irq_calls[1] = 0;
	g_dma_irq_calls[0] = g_dma_irq_calls[1] = 0;
	g_iop_irq_calls = 0;
	g_dma_irq_pending[0] = g_dma_irq_pending[1] = false;
	g_output_hash = FNV_OFFSET;
	g_event_hash = FNV_OFFSET;
	g_capture_output = true;

	HW_DMA4_MADR = 0x100000 + sc.seed * 0x40;
	HW_DMA7_MADR = 0x180000 + sc.seed * 0x40;
	HW_DMA4_TADR = HW_DMA4_MADR + 0x800;
	HW_DMA7_TADR = HW_DMA7_MADR + 0x800;
	HW_DMA4_CHCR = sc.input_dma_progress ? 0x01000000 : 0;
	HW_DMA7_CHCR = sc.input_dma_progress ? 0x01000000 : 0;

	Rng rng(0x123456789abcdef0ull + sc.seed);

	for (int i = 0; i < 0x100000; i++)
		spu2M_Write(u32(i), s16(rng.next() & 0xffff));

	for (int c = 0; c < 2; c++)
	{
		V_Core& core = Cores[c];
		core.CoreEnabled = 1;
		core.FxEnable = sc.reverb;
		core.IRQEnable = sc.irq;
		core.IRQA = c ? sc.irqa1 : sc.irqa0;
		core.NoiseClk = uint8_t((sc.seed + c * 11) & 0x3f);
		core.NoiseOut = 0x5a5a + c * 977;
		core.InputDataTransferred = sc.input_dma_progress ? 0x20 + c * 0x11 : 0;
		core.TSA = core.ActiveTSA = c ? 0x5000 : 0x4000;
		core.MasterVol.Left.RegSet(0x2800 + c * 0x120);
		core.MasterVol.Right.RegSet(0x2a00 + c * 0x100);
		core.ExtVol = V_VolumeLR(0x5000 - c * 0x300);
		core.InpVol = V_VolumeLR(0x3f00 + c * 0x180);
		core.FxVol = V_VolumeLR(sc.reverb ? 0x4200 + c * 0x240 : 0);
		core.EffectsStartA = c ? 0x9000 : 0x8000;
		core.EffectsEndA = c ? 0x9fff : 0x8fff;
		core.Revb.IN_COEF_L = 0x4200;
		core.Revb.IN_COEF_R = 0x4000;
		core.Revb.IIR_VOL = 0x3100;
		core.Revb.WALL_VOL = 0x5200;
		core.Revb.APF1_SIZE = 0x20;
		core.Revb.APF2_SIZE = 0x18;
		core.Revb.APF1_VOL = 0x2f00;
		core.Revb.APF2_VOL = -0x2400;
		core.Revb.COMB1_VOL = 0x2600;
		core.Revb.COMB2_VOL = -0x2100;
		core.Revb.COMB3_VOL = 0x1d00;
		core.Revb.COMB4_VOL = -0x1800;
		core.Revb.SAME_L_SRC = 0x40;
		core.Revb.SAME_R_SRC = 0x44;
		core.Revb.DIFF_L_SRC = 0x50;
		core.Revb.DIFF_R_SRC = 0x54;
		core.Revb.SAME_L_DST = 0x60;
		core.Revb.SAME_R_DST = 0x64;
		core.Revb.DIFF_L_DST = 0x70;
		core.Revb.DIFF_R_DST = 0x74;
		core.Revb.COMB1_L_SRC = 0x80;
		core.Revb.COMB1_R_SRC = 0x84;
		core.Revb.COMB2_L_SRC = 0x88;
		core.Revb.COMB2_R_SRC = 0x8c;
		core.Revb.COMB3_L_SRC = 0x90;
		core.Revb.COMB3_R_SRC = 0x94;
		core.Revb.COMB4_L_SRC = 0x98;
		core.Revb.COMB4_R_SRC = 0x9c;
		core.Revb.APF1_L_DST = 0xa8;
		core.Revb.APF1_R_DST = 0xac;
		core.Revb.APF2_L_DST = 0xb8;
		core.Revb.APF2_R_DST = 0xbc;

		int active = c ? sc.active1 : sc.active0;
		for (uint v = 0; v < V_Core::NumVoices; v++)
		{
			V_Voice& voice = core.Voices[v];
			u32 base = 0x3000 + c * 0x8000 + v * 0x100;
			bool finite_stop = ((v + c + sc.seed) % 7) == 0;
			for (int b = 0; b < 8; b++)
			{
				int flags = 0;
				if (b == 0)
					flags |= 4;
				if (!finite_stop || b != 7)
					flags |= 2;
				if (b == 7)
					flags |= 1;
				write_adpcm_block(rng, base + b * 8, int(rng.range(12)), int(rng.range(5)), flags);
			}

			voice.StartA = base;
			voice.LoopStartA = base;
			voice.Pitch = uint16_t(0x0200 + rng.range(0x3a00));
			voice.Modulated = (v > 0 && ((v + sc.seed) % 5) == 0);
			voice.Noise = ((v + c * 3 + sc.seed) % 6) == 0;
			voice.Volume.Left.RegSet(uint16_t(0x1800 + rng.range(0x5000)));
			voice.Volume.Right.RegSet(uint16_t(0x1800 + rng.range(0x5000)));
			if ((v % 8) == 2)
			{
				voice.Volume.Left.Reg_VOL = uint16_t(0x8000 | (rng.next() & 0x7fff));
				voice.Volume.Left.Value = int16_t((rng.next() & 0x7fff) << 1);
				voice.Volume.Left.Counter = rng.range(0x7fff);
			}
			voice.ADSR.regADSR1 = uint16_t(rng.next() & 0xffff);
			voice.ADSR.regADSR2 = uint16_t(rng.next() & 0xffff);
			voice.ADSR.UpdateCache();
			voice.Start();
			voice.ADSR.Value = int32_t(rng.range(0x7fff));
			voice.ADSR.Counter = rng.range(0x7fff);
			if (v >= active)
			{
				voice.ADSR.Phase = V_ADSR::PHASE_STOPPED;
				voice.ADSR.Value = 0;
			}
			else if ((v % 9) == 3)
				voice.ADSR.Phase = V_ADSR::PHASE_RELEASE;
			else if ((v % 9) == 5)
				voice.ADSR.Phase = V_ADSR::PHASE_SUSTAIN;
			else if ((v % 9) == 7)
				voice.ADSR.Phase = V_ADSR::PHASE_DECAY;

			core.VoiceGates[v].DryL = (v % 4 == 1) ? 0 : -1;
			core.VoiceGates[v].DryR = (v % 4 == 2) ? 0 : -1;
			core.VoiceGates[v].WetL = (sc.reverb && v % 3 != 1) ? -1 : 0;
			core.VoiceGates[v].WetR = (sc.reverb && v % 3 != 2) ? -1 : 0;
		}

		core.DryGate.InpL = -1;
		core.DryGate.InpR = -1;
		core.WetGate.InpL = sc.reverb ? -1 : 0;
		core.WetGate.InpR = sc.reverb ? -1 : 0;
		core.DryGate.SndL = -1;
		core.DryGate.SndR = -1;
		core.WetGate.SndL = sc.reverb ? -1 : 0;
		core.WetGate.SndR = sc.reverb ? -1 : 0;
		if (c == 1)
		{
			core.DryGate.ExtL = -1;
			core.DryGate.ExtR = -1;
			core.WetGate.ExtL = sc.reverb ? -1 : 0;
			core.WetGate.ExtR = sc.reverb ? -1 : 0;
		}
	}
}

static void hash_volume_slide(uint64_t& h, const V_VolumeSlide& v)
{
	hash_u16(h, v.Reg_VOL);
	hash_u32(h, v.Counter);
	hash_s32(h, v.Value);
}

static void hash_core_gate(uint64_t& h, const V_CoreGates& gate)
{
	hash_s32(h, gate.InpL);
	hash_s32(h, gate.InpR);
	hash_s32(h, gate.SndL);
	hash_s32(h, gate.SndR);
	hash_s32(h, gate.ExtL);
	hash_s32(h, gate.ExtR);
}

static void hash_core_regs(uint64_t& h, const V_CoreRegs& regs)
{
	hash_u32(h, regs.PMON);
	hash_u32(h, regs.NON);
	hash_u32(h, regs.VMIXL);
	hash_u32(h, regs.VMIXR);
	hash_u32(h, regs.VMIXEL);
	hash_u32(h, regs.VMIXER);
	hash_u32(h, regs.ENDX);
	hash_u16(h, regs.MMIX);
	hash_u16(h, regs.STATX);
	hash_u16(h, regs.ATTR);
	hash_u16(h, regs._1AC);
}

static void hash_reverb_regs(uint64_t& h, const V_Reverb& r)
{
	hash_s16(h, r.IN_COEF_L);
	hash_s16(h, r.IN_COEF_R);
	hash_u32(h, r.APF1_SIZE);
	hash_u32(h, r.APF2_SIZE);
	hash_s16(h, r.APF1_VOL);
	hash_s16(h, r.APF2_VOL);
	hash_u32(h, r.SAME_L_SRC);
	hash_u32(h, r.SAME_R_SRC);
	hash_u32(h, r.DIFF_L_SRC);
	hash_u32(h, r.DIFF_R_SRC);
	hash_u32(h, r.SAME_L_DST);
	hash_u32(h, r.SAME_R_DST);
	hash_u32(h, r.DIFF_L_DST);
	hash_u32(h, r.DIFF_R_DST);
	hash_s16(h, r.IIR_VOL);
	hash_s16(h, r.WALL_VOL);
	hash_u32(h, r.COMB1_L_SRC);
	hash_u32(h, r.COMB1_R_SRC);
	hash_u32(h, r.COMB2_L_SRC);
	hash_u32(h, r.COMB2_R_SRC);
	hash_u32(h, r.COMB3_L_SRC);
	hash_u32(h, r.COMB3_R_SRC);
	hash_u32(h, r.COMB4_L_SRC);
	hash_u32(h, r.COMB4_R_SRC);
	hash_s16(h, r.COMB1_VOL);
	hash_s16(h, r.COMB2_VOL);
	hash_s16(h, r.COMB3_VOL);
	hash_s16(h, r.COMB4_VOL);
	hash_u32(h, r.APF1_L_DST);
	hash_u32(h, r.APF1_R_DST);
	hash_u32(h, r.APF2_L_DST);
	hash_u32(h, r.APF2_R_DST);
}

static void hash_state(uint64_t& h)
{
	hash_u16(h, OutPos);
	hash_u16(h, InputPos);
	hash_u32(h, Cycles);
	hash_s32(h, PlayMode);
	hash_u32(h, g_irq_calls[0]);
	hash_u32(h, g_irq_calls[1]);
	hash_u32(h, g_dma_irq_calls[0]);
	hash_u32(h, g_dma_irq_calls[1]);
	hash_u32(h, g_iop_irq_calls);
	hash_u32(h, g_dma_irq_pending[0]);
	hash_u32(h, g_dma_irq_pending[1]);
	hash_u32(h, uint32_t(g_event_hash));
	hash_u32(h, uint32_t(g_event_hash >> 32));
	hash_u16(h, Spdif.Out);
	hash_u16(h, Spdif.Info);
	hash_u16(h, Spdif.Unknown1);
	hash_u16(h, Spdif.Mode);
	hash_u16(h, Spdif.Media);
	hash_u16(h, Spdif.Unknown2);
	hash_u16(h, Spdif.Protection);
	hash_u32(h, HW_DMA4_MADR);
	hash_u32(h, HW_DMA4_BCR);
	hash_u32(h, HW_DMA4_CHCR);
	hash_u32(h, HW_DMA4_TADR);
	hash_u32(h, HW_DMA7_MADR);
	hash_u32(h, HW_DMA7_BCR);
	hash_u32(h, HW_DMA7_CHCR);
	hash_u32(h, HW_DMA7_TADR);
	hash_bytes(h, _spu2mem, sizeof(_spu2mem));

	for (int c = 0; c < 2; c++)
	{
		const V_Core& core = Cores[c];
		hash_u32(h, core.Index);
		hash_volume_slide(h, core.MasterVol.Left);
		hash_volume_slide(h, core.MasterVol.Right);
		hash_s32(h, core.ExtVol.Left);
		hash_s32(h, core.ExtVol.Right);
		hash_s32(h, core.InpVol.Left);
		hash_s32(h, core.InpVol.Right);
		hash_s32(h, core.FxVol.Left);
		hash_s32(h, core.FxVol.Right);
		hash_u32(h, core.IRQA);
		hash_u32(h, core.IRQEnable);
		hash_u32(h, core.FxEnable);
		hash_u32(h, core.Mute);
		hash_u32(h, core.NoiseClk);
		hash_u32(h, core.NoiseCnt);
		hash_u32(h, core.NoiseOut);
		hash_u32(h, core.TSA);
		hash_u32(h, core.ActiveTSA);
		hash_u32(h, core.InputDataLeft);
		hash_u32(h, core.InputDataTransferred);
		hash_u32(h, core.InputPosWrite);
		hash_u32(h, core.InputDataProgress);
		hash_u32(h, uint32_t(core.DMAICounter));
		hash_u32(h, uint32_t(core.LastClock));
		hash_u32(h, core.AdmaInProgress);
		hash_u32(h, core.DmaMode);
		hash_u32(h, core.CoreEnabled);
		hash_u32(h, core.EffectsStartA);
		hash_u32(h, core.EffectsEndA);
		hash_u32(h, core.RevbSampleBufPos);
		hash_bytes(h, core.RevbDownBuf, sizeof(core.RevbDownBuf));
		hash_bytes(h, core.RevbUpBuf, sizeof(core.RevbUpBuf));
		hash_reverb_regs(h, core.Revb);
		hash_core_gate(h, core.DryGate);
		hash_core_gate(h, core.WetGate);
		hash_core_regs(h, core.Regs);
		hash_s32(h, core.LastEffect.Left);
		hash_s32(h, core.LastEffect.Right);

		for (uint v = 0; v < V_Core::NumVoices; v++)
		{
			const V_Voice& voice = core.Voices[v];
			hash_volume_slide(h, voice.Volume.Left);
			hash_volume_slide(h, voice.Volume.Right);
			hash_u32(h, voice.ADSR.reg32);
			hash_u32(h, voice.ADSR.Counter);
			hash_s32(h, voice.ADSR.Value);
			hash_u32(h, voice.ADSR.Phase);
			for (const auto& phase : voice.ADSR.CachedPhases)
			{
				hash_u32(h, phase.Decr);
				hash_u32(h, phase.Exp);
				hash_u32(h, phase.Shift);
				hash_s32(h, phase.Step);
				hash_s32(h, phase.Target);
			}
			hash_u16(h, voice.Pitch);
			hash_u32(h, voice.LoopStartA);
			hash_u32(h, voice.StartA);
			hash_u32(h, voice.NextA);
			hash_s32(h, voice.Prev1);
			hash_s32(h, voice.Prev2);
			hash_u32(h, voice.Modulated);
			hash_u32(h, voice.Noise);
			hash_s32(h, voice.LoopMode);
			hash_s32(h, voice.LoopFlags);
			hash_s32(h, voice.SP);
			hash_s32(h, voice.OutX);
			for (int sample : voice.DecodeFifo)
				hash_s32(h, sample);
			hash_u32(h, voice.DecPosWrite);
			hash_u32(h, voice.DecPosRead);
			hash_s32(h, core.VoiceGates[v].DryL);
			hash_s32(h, core.VoiceGates[v].DryR);
			hash_s32(h, core.VoiceGates[v].WetL);
			hash_s32(h, core.VoiceGates[v].WetR);
		}
	}

	for (int i = 0; i < pcm_BlockCount; i++)
	{
		const PcmCacheEntry& e = pcm_cache_data[i];
		if (!e.Validated && !e.Prev1 && !e.Prev2)
			continue;
		hash_u32(h, uint32_t(i));
		hash_bytes(h, e.Sampledata, sizeof(e.Sampledata));
		hash_s16(h, e.Prev1);
		hash_s16(h, e.Prev2);
		hash_u32(h, e.Validated);
	}
}

static uint64_t run_scenario(const Scenario& sc, bool benchmark)
{
	Scenario run = sc;
	if (benchmark)
		run.samples *= 20;
	setup_scenario(run);
	g_capture_output = !benchmark;
	auto begin = std::chrono::steady_clock::now();
	for (int i = 0; i < run.samples; i++)
	{
		spu2Mix();
		Cycles++;
	}
	auto end = std::chrono::steady_clock::now();

	uint64_t h = g_capture_output ? g_output_hash : FNV_OFFSET;
	hash_state(h);
	double ns = std::chrono::duration<double, std::nano>(end - begin).count() / run.samples;
	std::printf("%s seed=%u samples=%d hash=%016" PRIx64 " ns_per_sample=%.2f irq=%u/%u dmairq=%u/%u\n",
		sc.name, sc.seed, run.samples, h, ns, g_irq_calls[0], g_irq_calls[1], g_dma_irq_calls[0], g_dma_irq_calls[1]);
	return h;
}

int main(int argc, char** argv)
{
	bool benchmark = argc > 1 && std::string(argv[1]) == "bench";
	spu2Mix = isa_native::spu2Mix;
	ReverbDownsample = isa_native::ReverbDownsample;
	ReverbUpsample = isa_native::ReverbUpsample;

	static const Scenario scenarios[] = {
		{"full_reverb_voices", 1, 4096, true, true, true, 24, 22, 0, 0x8800, 0x9400},
		{"noise_cache_release", 2, 3072, false, false, true, 20, 18, 0, 0x400, 0xc00},
		{"dry_input_external", 3, 2048, false, true, true, 18, 24, 0, 0x2000, 0x2400},
		{"reverb_sparse_release", 4, 2048, true, false, true, 10, 12, 0, 0x8800, 0x9400},
		{"cdda_hifi_input", 5, 1024, false, true, true, 8, 8, 8, 0x2000, 0x2400},
		{"bypass_input_irq", 6, 1024, false, true, true, 12, 12, 2, 0x2000, 0x2400},
		{"voice_irq_header_word", 7, 1536, false, false, true, 12, 12, 0, 0x3000, 0xb001},
	};

	uint64_t combined = FNV_OFFSET;
	for (const Scenario& sc : scenarios)
	{
		uint64_t h = run_scenario(sc, benchmark);
		if (!benchmark)
		{
			for (int i = 0; i < 8; i++)
				hash_byte(combined, uint8_t(h >> (i * 8)));
		}
	}

	if (!benchmark)
		std::printf("combined=%016" PRIx64 "\n", combined);
	return 0;
}
