# Binary Trace: Sony BIONZ XR Hardware `VSM` (Waveform / Vectorscope / Histogram) — FX3 Ver. `7.02` vs FX6 Ver. `6.02`

## Executive Verdict
| Subsystem | FX6 Ver. `6.02` (`cpapp-b.bin`) | FX3 Ver. `7.02` (`cpapp-b.bin`) | Verdict |
| :--- | :--- | :--- | :--- |
| `VDF::VdfSrvcCmdSetVsm` (front-end service, cmd `0x217`, reply `0x1217`) | **LIVE** (`vt=0xce4904`, `Exec=0x609ea4`, `OnStart=0x609fc2`, sender `0x60a070`) | **LIVE** (`vt=0xb7ea50`, `Exec=0x5f8214`, `OnStart=0x5f832c`, sender `0x5f8400`) | Identical instruction-for-instruction Thumb-2 code in both cameras! |
| `0x2001:0xF00F` hardware VSM device receiver (`DevCmdSetVsm` / `DevSdiCmdUpdateVsm`) | **LIVE** (`0x61c0a6` receiver + `DevSdiCmdUpdateVsm` `vt=0xce6ac8`) | **STRIPPED** (0 device-layer `0xF00F` receivers in FX3 `cpapp-b.bin`) | Sony stripped the BIONZ XR VSM device-layer driver out of FX3 `7.02` at compile time. |
| `cpActVSMWidgetService` (OSD bitmap compositor for VSM DMA output) | **LIVE** (`Waveform`, `Vector`, `Histogram`, dual zebra lines) | **STRIPPED** | FX6-only UI widget. |
| `VDF::DevCmdSetHistogram` + `DevCmdUpdateYuvPin::ExecuteHistogram` + `PQD_Histogram_YDET` | **LIVE** (`vt=0xce5294`, `0x60ed74`) | **LIVE** (`vt=0xb7f3b4`, `0x5fcf72`, `allocDmm_SetHistogram()`) | Full hardware YDET histogram is live on BOTH cameras. |
| `VDF::DevCmdSetMonitorLut` (33×33×33 hardware preview 3D LUT) | **LIVE** (`vt=0xce5478`, `0x610258`) | **LIVE** (`vt=0xb7f598`, `0x5fe48e`) | 60 fps zero-CPU hardware Monitor LUT on BOTH cameras. |
| `VDF::DevCmdUpdateYuvPin` (live-view preview YUV DMM pools) | **LIVE** (`vt=0xce5a40`, `0x614bb0`, shared keys `0x551`, `0x3f6`, `0x689`, `0x647`) | **LIVE** (`vt=0xb7fb68`, `0x602ee2`, shared keys `0x551`, `0x3f6`, `0x689`, `0x647`) | **Best cross-camera scope data source** — unlocks full custom scopes on BOTH FX3 and FX6! |

---

## Exact `VDF::VdfSrvcCmdSetVsm` Wire Protocol (`0x2001:0xF00F`)
Disassembled from `FX3 0x5f84ae..0x5f850e` and `FX6 0x60a11e..0x60a17e` (100% identical packet layout):

```c
struct vdf_vsm_hw_msg {
    uint16_t subsys_id;   /* +0x00: 0x2001 (VDF subsystem) */
    uint16_t opcode;      /* +0x02: 0xF00F (VSM hardware configure) */
    uint16_t payload_len; /* +0x04: 0x0010 (16 bytes) */
    uint16_t version;     /* +0x06: 0x0001 */
    uint8_t  pin_id;      /* +0x08: from VDF subsystem vtable[+0x2f0] */
    uint8_t  cfg[5];      /* +0x09..+0x0d: from subsystem vtable[+0x278..+0x2b8] (freq/size/signal/level) */
    uint8_t  vsm_type;    /* +0x0e: 0=Waveform, 1=Vectorscope, 2=Histogram, 3=Off (rejects >= 4) */
    uint8_t  reserved;    /* +0x0f: 0x00 */
};
/* Sent to RTOS mailbox 0x9059000e via bl 0x1e8298 (FX3) / bl 0x1e3dc8 (FX6) */
```

## Zero-Flicker OSD Hook Exports (Both Cameras!)
Both cameras export the exact same GRM framebuffer synchronization C API:
- **FX3 `7.02` (`libObj.so`):**
  - `GRM_fbrmRegisterDrawCompletionCb` (`+0x0f3884`)
  - `GRM_fbrmLockSwap` (`+0x0f3820`)
  - `GRM_bitmapGetPhysicalAddress` (`+0x0fb594`), `GRM_bitmapWriteLockBits` (`+0x0fb5e4`)
  - GRM Screen Manager singleton already proven in `opengated.c` at `libObj.so + 0x2ce528` (`640×480` RGBA4444 front/back buffers).
- **FX6 `6.02` (`libgrm.so`):**
  - `GRM_fbrmRegisterDrawCompletionCb` (`+0x023794`)
  - `GRM_fbrmLockSwap` (`+0x023730`), `GRM_fbrmUnlockSwap` (`+0x02374c`)
  - `GRM_fbrmPrepareSwap` (`+0x023580`), `GRM_fbrmUpdate` (`+0x0235a8`)
  - `GRM_bitmapGetPhysicalAddress` (`+0x0268d8`), `GRM_bitmapGetLogicalAddress` (`+0x0268ec`)

## Engineering Takeaway
- **Do NOT waste time trying to trigger `VdfSrvcCmdSetVsm` on FX3 `7.02`:** even though Sony left the `VdfSrvcCmdSetVsm` sender compiled in, the `0x2001:0xF00F` hardware VSM device receiver was stripped from FX3's `cpapp-b.bin`.
- **On FX3 AND FX6, the winning architecture is `Live-View YUV DMM → og_scopes.c` (Track B) + `33³ Monitor LUTs` (Track A):** works on both cameras, gives **EL Zone False Color + Luma Waveform + RGB Parade + Vectorscope (with Skin-Tone I-line) + Grey-Card Spot IRE/Stops/ΔK/ΔG-M WB Meter**, and hooks `GRM_fbrmRegisterDrawCompletionCb` for zero-flicker OSD compositing.
