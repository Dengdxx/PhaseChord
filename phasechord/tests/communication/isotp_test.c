/** @file isotp_test.c
 *  @brief 验证 CAN FD ISO-TP（ISO
 * 15765-2:2016）分片、重组、流控、节流及超时回绕处理。
 */

#include "communication/isotp.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

static void ExpectArrayEq(const uint8_t* a, const uint8_t* b, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    assert(a[i] == b[i]);
  }
}

static void TestSingleFrameAndErrors(void) {
  uint8_t rx_buf[128];
  IsoTp tp;
  const IsoTpConfig cfg = {rx_buf, sizeof(rx_buf), 2, 0, 250, 250};
  IsoTp_Init(&tp, &cfg);

  /* 发送侧短单帧（<=7B -> 8B 帧）及零填充校验。 */
  const uint8_t msg[5] = {'i', 'n', 'f', 'o', '\n'};
  assert(IsoTp_Send(&tp, msg, sizeof(msg)));
  assert(IsoTp_TxBusy(&tp) && IsoTp_HasPendingTx(&tp));
  assert(!IsoTp_Send(&tp, msg, 1));

  uint8_t frame[ISOTP_MAX_FRAME_SIZE];
  uint8_t frame_len = 0;
  memset(frame, 0xAA, sizeof(frame));
  assert(IsoTp_NextTxFrame(&tp, 10, frame, &frame_len) && frame_len == 8u);
  assert(frame[0] == 0x05 && memcmp(&frame[1], msg, 5) == 0);
  assert(frame[6] == 0x00 && frame[7] == 0x00);
  assert(!IsoTp_TxBusy(&tp) && !IsoTp_HasPendingTx(&tp));
  assert(!IsoTp_NextTxFrame(&tp, 10, frame, &frame_len));

  /* 非法参数检查。 */
  assert(!IsoTp_Send(&tp, NULL, 3));
  assert(!IsoTp_Send(&tp, msg, 0));
  assert(!IsoTp_Send(&tp, msg, ISOTP_MAX_LENGTH + 1u));

  /* 非法单帧 DLC / SF_DL 校验（含 Table 12 CAN FD 单帧最短/最长约束）。 */
  uint8_t bad_sf0[8] = {0x00, 0};
  assert(IsoTp_OnFrame(&tp, bad_sf0, 8, 10) == ISOTP_EVENT_RX_ERROR);
  uint8_t bad_sf8[8] = {0x08, 0};
  assert(IsoTp_OnFrame(&tp, bad_sf8, 8, 10) == ISOTP_EVENT_RX_ERROR);
  uint8_t bad_dlc[8] = {0x04, 'a', 'b', 'c'};
  assert(IsoTp_OnFrame(&tp, bad_dlc, 4, 10) == ISOTP_EVENT_RX_ERROR);
  uint8_t bad_fd_dlc[12] = {0};
  assert(IsoTp_OnFrame(&tp, bad_fd_dlc, 9, 10) == ISOTP_EVENT_RX_ERROR);
  /* DLC=12 时 SF_DL 仅允许 8..10；7 与 11 均违反 Table 12。 */
  uint8_t bad_fd_min[12] = {0x00, 7u};
  assert(IsoTp_OnFrame(&tp, bad_fd_min, 12, 10) == ISOTP_EVENT_RX_ERROR);
  uint8_t bad_fd_max[12] = {0x00, 11u};
  assert(IsoTp_OnFrame(&tp, bad_fd_max, 12, 10) == ISOTP_EVENT_RX_ERROR);
  uint8_t bad_fd_nonzero_low[12] = {0x01, 8u};
  assert(IsoTp_OnFrame(&tp, bad_fd_nonzero_low, 12, 10) ==
         ISOTP_EVENT_RX_ERROR);

  /* 正常接收短单帧且未消费前保护缓冲不被覆盖。 */
  assert(IsoTp_OnFrame(&tp, frame, frame_len, 11) == ISOTP_EVENT_RX_COMPLETE);
  assert(IsoTp_RxReady(&tp));
  size_t rx_len = 0;
  const uint8_t* rx = IsoTp_RxData(&tp, &rx_len);
  assert(rx == rx_buf && rx_len == 5);
  ExpectArrayEq(rx, msg, 5);

  const uint8_t second_sf[8] = {0x02, 'O', 'K', 0, 0, 0, 0, 0};
  assert(IsoTp_OnFrame(&tp, second_sf, 8, 12) == ISOTP_EVENT_RX_ERROR);
  rx = IsoTp_RxData(&tp, &rx_len);
  assert(rx_len == 5 && memcmp(rx, msg, 5) == 0);
  IsoTp_ConsumeRx(&tp);

  /* 覆盖全部 CAN FD 扩展单帧长度边界（8..62B -> 12..64B 帧）。 */
  static const struct {
    uint8_t data_len;
    uint8_t expected_dlc;
  } fd_sf_cases[] = {
      {8u, 12u},  {10u, 12u}, {11u, 16u}, {14u, 16u}, {15u, 20u},
      {18u, 20u}, {19u, 24u}, {22u, 24u}, {23u, 32u}, {30u, 32u},
      {31u, 48u}, {46u, 48u}, {47u, 64u}, {62u, 64u},
  };
  for (size_t c = 0; c < sizeof(fd_sf_cases) / sizeof(fd_sf_cases[0]); ++c) {
    uint8_t tx_data[ISOTP_SF_MAX_DATA_SIZE];
    for (uint8_t i = 0; i < fd_sf_cases[c].data_len; ++i) {
      tx_data[i] = (uint8_t)(0x30u + i);
    }
    assert(IsoTp_Send(&tp, tx_data, fd_sf_cases[c].data_len));
    memset(frame, 0xCC, sizeof(frame));
    assert(IsoTp_NextTxFrame(&tp, 20, frame, &frame_len));
    assert(frame_len == fd_sf_cases[c].expected_dlc);
    assert(frame[0] == 0x00 && frame[1] == fd_sf_cases[c].data_len);
    for (uint8_t pad = (uint8_t)(2u + fd_sf_cases[c].data_len); pad < frame_len;
         ++pad) {
      assert(frame[pad] == 0x00);
    }
    assert(!IsoTp_TxBusy(&tp));
    assert(IsoTp_OnFrame(&tp, frame, frame_len, 21) == ISOTP_EVENT_RX_COMPLETE);
    rx = IsoTp_RxData(&tp, &rx_len);
    assert(rx_len == fd_sf_cases[c].data_len);
    ExpectArrayEq(rx, tx_data, fd_sf_cases[c].data_len);
    IsoTp_ConsumeRx(&tp);
  }
}

static void RunLoopback(size_t payload_len, uint8_t rx_bs, uint8_t rx_stmin,
                        uint32_t expected_step_ms) {
  static uint8_t payload[1536];
  for (size_t i = 0; i < payload_len; ++i) {
    payload[i] = (uint8_t)((i * 37u + 11u) & 0xFFu);
  }
  uint8_t a_rx[1536], b_rx[1536];
  IsoTp a, b;
  const IsoTpConfig cfg_a = {a_rx, sizeof(a_rx), 2, 0, 250, 250};
  const IsoTpConfig cfg_b = {b_rx, sizeof(b_rx), rx_bs, rx_stmin, 250, 250};
  IsoTp_Init(&a, &cfg_a);
  IsoTp_Init(&b, &cfg_b);

  assert(IsoTp_Send(&a, payload, payload_len));
  uint32_t now = 1000;
  bool completed = false;
  for (int iter = 0; iter < 2000 && !completed; ++iter) {
    uint8_t frame[ISOTP_MAX_FRAME_SIZE];
    uint8_t frame_len = 0;
    if (IsoTp_NextTxFrame(&a, now, frame, &frame_len)) {
      const uint32_t ev = IsoTp_OnFrame(&b, frame, frame_len, now);
      assert((ev & (ISOTP_EVENT_RX_ERROR | ISOTP_EVENT_TX_ERROR)) == 0);
      if (ev & ISOTP_EVENT_RX_COMPLETE) {
        completed = true;
      }
    } else if (IsoTp_NextTxFrame(&b, now, frame, &frame_len)) {
      const uint32_t ev = IsoTp_OnFrame(&a, frame, frame_len, now);
      assert((ev & (ISOTP_EVENT_RX_ERROR | ISOTP_EVENT_TX_ERROR)) == 0);
    } else {
      assert(expected_step_ms > 0);
      now += expected_step_ms;
    }
    assert(IsoTp_PollTimeouts(&a, now) == ISOTP_EVENT_NONE);
    assert(IsoTp_PollTimeouts(&b, now) == ISOTP_EVENT_NONE);
  }
  assert(completed);
  assert(!IsoTp_TxBusy(&a));
  size_t got_len = 0;
  const uint8_t* got = IsoTp_RxData(&b, &got_len);
  assert(got == b_rx && got_len == payload_len);
  ExpectArrayEq(got, payload, payload_len);
  IsoTp_ConsumeRx(&b);
}

static void TestMultiFrameVariants(void) {
  RunLoopback(63, 2, 0, 0);
  RunLoopback(64, 2, 0, 0);
  RunLoopback(125, 1, 0, 0);
  RunLoopback(126, 2, 0, 0);
  RunLoopback(188, 0, 0, 0);
  RunLoopback(1536, 2, 0, 0);
  /* STmin=2 ms、BS=3 的节流测试。 */
  RunLoopback(512, 3, 2, 1);
}

static void TestStminDecodingAndPacing(void) {
  uint8_t rx_buf[64];
  IsoTp tp;
  const IsoTpConfig cfg = {rx_buf, sizeof(rx_buf), 0, 0, 250, 250};
  IsoTp_Init(&tp, &cfg);

  /* 62 + 63*3 + 10 = 261B，产生 1 个 FF（64B）与 4 个 CF。 */
  uint8_t data[261];
  for (size_t i = 0; i < sizeof(data); ++i) {
    data[i] = (uint8_t)i;
  }
  assert(IsoTp_Send(&tp, data, sizeof(data)));
  uint8_t frame[ISOTP_MAX_FRAME_SIZE];
  uint8_t frame_len = 0;
  assert(IsoTp_NextTxFrame(&tp, 100, frame, &frame_len));
  assert(frame_len == ISOTP_MAX_FRAME_SIZE && (frame[0] >> 4) == ISOTP_PCI_FF);

  /* 0xF1..0xF9（100..900 us）向上取整为 1 ms。 */
  const uint8_t fc_us[3] = {0x30, 2, 0xF5};
  assert(IsoTp_OnFrame(&tp, fc_us, 3, 101) == ISOTP_EVENT_NONE);
  /* 块内首帧 CF 立即发送。 */
  assert(IsoTp_NextTxFrame(&tp, 101, frame, &frame_len));
  assert(frame_len == ISOTP_MAX_FRAME_SIZE && frame[0] == 0x21);
  /* 同毫秒内第二帧被 STmin=1 ms 节流。 */
  assert(!IsoTp_NextTxFrame(&tp, 101, frame, &frame_len));
  assert(IsoTp_HasPendingTx(&tp));
  assert(IsoTp_NextTxFrame(&tp, 102, frame, &frame_len));
  assert(frame_len == ISOTP_MAX_FRAME_SIZE && frame[0] == 0x22);

  /* 保留 STmin 值 0x80 按 ISO 15765-2 视为 127 ms；
   * 跨块续传仍须距上一帧 CF（t=102）满 127 ms。 */
  const uint8_t fc_reserved[3] = {0x30, 0, 0x80};
  assert(IsoTp_OnFrame(&tp, fc_reserved, 3, 105) == ISOTP_EVENT_NONE);
  assert(!IsoTp_NextTxFrame(&tp, 105, frame, &frame_len));
  assert(!IsoTp_NextTxFrame(&tp, 228, frame, &frame_len));
  assert(IsoTp_NextTxFrame(&tp, 229, frame, &frame_len));
  assert(frame_len == ISOTP_MAX_FRAME_SIZE && frame[0] == 0x23);
  assert(!IsoTp_NextTxFrame(&tp, 355, frame, &frame_len));
  assert(IsoTp_NextTxFrame(&tp, 356, frame, &frame_len));
  assert(frame_len == 12u && frame[0] == 0x24);
  assert(!IsoTp_TxBusy(&tp));
}

static void TestCrossBlockStminPacing(void) {
  uint8_t rx_buf[64];
  IsoTp tp;
  const IsoTpConfig cfg = {rx_buf, sizeof(rx_buf), 0, 0, 250, 250};
  IsoTp_Init(&tp, &cfg);

  /* BS=1、STmin=100：FF 后 CF1 立即发出，后续跨块 CF2 距 CF1 须满 100 ms；
   * 迟到 CTS 立即放行。 */
  uint8_t data[261];
  for (size_t i = 0; i < sizeof(data); ++i) {
    data[i] = (uint8_t)(i + 1u);
  }
  assert(IsoTp_Send(&tp, data, sizeof(data)));
  uint8_t frame[ISOTP_MAX_FRAME_SIZE];
  uint8_t frame_len = 0;
  assert(IsoTp_NextTxFrame(&tp, 0, frame, &frame_len));
  assert(frame_len == ISOTP_MAX_FRAME_SIZE && (frame[0] >> 4) == ISOTP_PCI_FF);

  const uint8_t fc_bs1[3] = {0x30, 1, 100};
  assert(IsoTp_OnFrame(&tp, fc_bs1, 3, 1) == ISOTP_EVENT_NONE);
  assert(IsoTp_NextTxFrame(&tp, 1, frame, &frame_len));
  assert(frame[0] == 0x21);

  assert(IsoTp_OnFrame(&tp, fc_bs1, 3, 2) == ISOTP_EVENT_NONE);
  assert(!IsoTp_NextTxFrame(&tp, 2, frame, &frame_len));
  assert(!IsoTp_NextTxFrame(&tp, 100, frame, &frame_len));
  assert(IsoTp_NextTxFrame(&tp, 101, frame, &frame_len));
  assert(frame[0] == 0x22);

  /* 等待超过 STmin 后收到 CTS，应立即发送 CF3。 */
  assert(IsoTp_OnFrame(&tp, fc_bs1, 3, 250) == ISOTP_EVENT_NONE);
  assert(IsoTp_NextTxFrame(&tp, 250, frame, &frame_len));
  assert(frame[0] == 0x23);

  assert(IsoTp_OnFrame(&tp, fc_bs1, 3, 350) == ISOTP_EVENT_NONE);
  assert(IsoTp_NextTxFrame(&tp, 350, frame, &frame_len));
  assert(frame[0] == 0x24 && frame_len == 12u);
  assert(!IsoTp_TxBusy(&tp));

  /* BS=2、STmin=100 跨 uint32_t 回绕时的块边界节流。 */
  const uint32_t t_ff = UINT32_MAX - 150u;
  const uint32_t t_cf1 = UINT32_MAX - 120u;
  const uint32_t t_cf2 = UINT32_MAX - 20u;
  assert(IsoTp_Send(&tp, data, sizeof(data)));
  assert(IsoTp_NextTxFrame(&tp, t_ff, frame, &frame_len));
  const uint8_t fc_bs2[3] = {0x30, 2, 100};
  assert(IsoTp_OnFrame(&tp, fc_bs2, 3, t_cf1) == ISOTP_EVENT_NONE);
  assert(IsoTp_NextTxFrame(&tp, t_cf1, frame, &frame_len));
  assert(frame[0] == 0x21);
  assert(!IsoTp_NextTxFrame(&tp, t_cf2 - 1u, frame, &frame_len));
  assert(IsoTp_NextTxFrame(&tp, t_cf2, frame, &frame_len));
  assert(frame[0] == 0x22);

  assert(IsoTp_OnFrame(&tp, fc_bs2, 3, UINT32_MAX - 10u) == ISOTP_EVENT_NONE);
  assert(!IsoTp_NextTxFrame(&tp, 78u, frame, &frame_len));
  assert(IsoTp_NextTxFrame(&tp, 79u, frame, &frame_len));
  assert(frame[0] == 0x23);
  assert(IsoTp_NextTxFrame(&tp, 179u, frame, &frame_len));
  assert(frame[0] == 0x24 && frame_len == 12u);
  assert(!IsoTp_TxBusy(&tp));
}

static void TestFlowControlWaitAndOverflow(void) {
  uint8_t rx_buf[64];
  IsoTp tp;
  const IsoTpConfig cfg = {rx_buf, sizeof(rx_buf), 2, 0, 250, 250};
  IsoTp_Init(&tp, &cfg);

  /* 接收超限 FF 应立刻排队 FC(OVFLW, 0, 0)。 */
  uint8_t big_ff[ISOTP_MAX_FRAME_SIZE] = {0x10, 65u};
  assert(IsoTp_OnFrame(&tp, big_ff, ISOTP_MAX_FRAME_SIZE, 10) ==
         ISOTP_EVENT_RX_ERROR);
  uint8_t fc[ISOTP_MAX_FRAME_SIZE];
  uint8_t fc_len = 0;
  assert(IsoTp_NextTxFrame(&tp, 10, fc, &fc_len) && fc_len == 8u);
  assert(fc[0] == 0x32 && fc[1] == 0 && fc[2] == 0);

  /* 32-bit 逃逸长度 FF（>= 4096）同样应排队 FC(OVFLW)；< 4096 为非法不发 FC。
   */
  uint8_t esc_bad[8] = {0x10, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0xAA, 0xBB};
  assert(IsoTp_OnFrame(&tp, esc_bad, 8, 10) == ISOTP_EVENT_RX_ERROR);
  assert(!IsoTp_NextTxFrame(&tp, 10, fc, &fc_len));
  uint8_t esc_big[8] = {0x10, 0x00, 0x00, 0x00, 0x10, 0x00, 0xAA, 0xBB};
  assert(IsoTp_OnFrame(&tp, esc_big, 8, 10) == ISOTP_EVENT_RX_ERROR);
  assert(IsoTp_NextTxFrame(&tp, 10, fc, &fc_len) && fc_len == 8u);
  assert(fc[0] == 0x32 && fc[1] == 0 && fc[2] == 0);

  /* 发送端收到 FC(WAIT) 刷新 N_Bs，超过上限中止。 */
  uint8_t tx_buf[80];
  memset(tx_buf, 0x55, sizeof(tx_buf));
  assert(IsoTp_Send(&tp, tx_buf, sizeof(tx_buf)));
  uint8_t frame[ISOTP_MAX_FRAME_SIZE];
  uint8_t frame_len = 0;
  assert(IsoTp_NextTxFrame(&tp, 100, frame, &frame_len));
  const uint8_t wait_fc[8] = {0x31, 0, 0, 0, 0, 0, 0, 0};
  uint32_t t = 300;
  for (int i = 0; i < ISOTP_MAX_WAIT_FRAMES; ++i) {
    assert(IsoTp_OnFrame(&tp, wait_fc, 8, t) == ISOTP_EVENT_NONE);
    assert(IsoTp_PollTimeouts(&tp, t + 249) == ISOTP_EVENT_NONE);
    t += 200;
  }
  assert(IsoTp_OnFrame(&tp, wait_fc, 8, t) == ISOTP_EVENT_TX_ERROR);
  assert(!IsoTp_TxBusy(&tp));

  /* 发送端收到 FC(OVFLW) 或短 FC 立即中止。 */
  assert(IsoTp_Send(&tp, tx_buf, sizeof(tx_buf)));
  assert(IsoTp_NextTxFrame(&tp, 10, frame, &frame_len));
  const uint8_t ovflw_fc[8] = {0x32, 0, 0};
  assert(IsoTp_OnFrame(&tp, ovflw_fc, 3, 12) == ISOTP_EVENT_TX_ERROR);
  assert(!IsoTp_TxBusy(&tp));

  assert(IsoTp_Send(&tp, tx_buf, sizeof(tx_buf)));
  assert(IsoTp_NextTxFrame(&tp, 10, frame, &frame_len));
  const uint8_t short_fc[2] = {0x30, 1};
  assert(IsoTp_OnFrame(&tp, short_fc, 2, 12) == ISOTP_EVENT_TX_ERROR);
  assert(!IsoTp_TxBusy(&tp));
}

static void TestRxErrorsInterruptAndTimeoutWrap(void) {
  uint8_t rx_buf[128];
  IsoTp tp;
  const IsoTpConfig cfg = {rx_buf, sizeof(rx_buf), 2, 0, 250, 250};
  IsoTp_Init(&tp, &cfg);

  /* 错序 SN 中止接收（FF 帧长 64B，携 62B；总长 70B，CF1 携 8B）。 */
  uint8_t ff1[ISOTP_MAX_FRAME_SIZE];
  memset(ff1, 'a', sizeof(ff1));
  ff1[0] = 0x10;
  ff1[1] = 70u;
  assert(IsoTp_OnFrame(&tp, ff1, ISOTP_MAX_FRAME_SIZE, 10) == ISOTP_EVENT_NONE);
  uint8_t fc[ISOTP_MAX_FRAME_SIZE];
  uint8_t fc_len = 0;
  assert(IsoTp_NextTxFrame(&tp, 10, fc, &fc_len));
  uint8_t bad_sn[12] = {0x22, 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n'};
  assert(IsoTp_OnFrame(&tp, bad_sn, 12, 11) == ISOTP_EVENT_RX_ERROR);
  assert(tp.rx_state == ISOTP_RX_IDLE);

  /* RX_RECEIVING 期间收到新 SF：报错并处理新消息。 */
  assert(IsoTp_OnFrame(&tp, ff1, ISOTP_MAX_FRAME_SIZE, 20) == ISOTP_EVENT_NONE);
  const uint8_t sf_new[8] = {0x03, 'p', 'i', 'n', 0, 0, 0, 0};
  assert(IsoTp_OnFrame(&tp, sf_new, 8, 21) ==
         (ISOTP_EVENT_RX_ERROR | ISOTP_EVENT_RX_COMPLETE));
  assert(!tp.fc_pending);
  size_t len = 0;
  const uint8_t* rx = IsoTp_RxData(&tp, &len);
  assert(len == 3 && memcmp(rx, "pin", 3) == 0);
  IsoTp_ConsumeRx(&tp);

  /* RX_RECEIVING 期间收到新 FF：报错并重新接收新 FF（64B FF + 8B CF 末帧）。 */
  assert(IsoTp_OnFrame(&tp, ff1, ISOTP_MAX_FRAME_SIZE, 30) == ISOTP_EVENT_NONE);
  uint8_t ff2[ISOTP_MAX_FRAME_SIZE];
  for (size_t i = 0; i < ISOTP_MAX_FRAME_SIZE; ++i) {
    ff2[i] = (uint8_t)('0' + (i % 10u));
  }
  ff2[0] = 0x10;
  ff2[1] = 66u;
  assert(IsoTp_OnFrame(&tp, ff2, ISOTP_MAX_FRAME_SIZE, 31) ==
         ISOTP_EVENT_RX_ERROR);
  assert(IsoTp_NextTxFrame(&tp, 31, fc, &fc_len));
  assert(fc[0] == 0x30);
  const uint8_t cf_end[8] = {0x21, 'X', 'Y', 'Z', 'W', 0, 0, 0};
  assert(IsoTp_OnFrame(&tp, cf_end, 5, 32) == ISOTP_EVENT_RX_COMPLETE);
  rx = IsoTp_RxData(&tp, &len);
  assert(len == 66 && memcmp(rx, &ff2[2], 62) == 0 &&
         memcmp(rx + 62, "XYZW", 4) == 0);
  IsoTp_ConsumeRx(&tp);

  /* uint32 时间回绕下校验 N_Cr 与 N_Bs 超时。 */
  const uint32_t wrap_start = UINT32_MAX - 100u;
  assert(IsoTp_OnFrame(&tp, ff2, ISOTP_MAX_FRAME_SIZE, wrap_start) ==
         ISOTP_EVENT_NONE);
  assert(IsoTp_NextTxFrame(&tp, wrap_start, fc, &fc_len));
  assert(IsoTp_PollTimeouts(&tp, wrap_start + 249u) == ISOTP_EVENT_NONE);
  assert(IsoTp_PollTimeouts(&tp, wrap_start + 250u) == ISOTP_EVENT_RX_ERROR);
  assert(tp.rx_state == ISOTP_RX_IDLE);

  uint8_t tx_buf[80];
  memset(tx_buf, 0x33, sizeof(tx_buf));
  assert(IsoTp_Send(&tp, tx_buf, sizeof(tx_buf)));
  uint8_t tx_frame[ISOTP_MAX_FRAME_SIZE];
  uint8_t tx_len = 0;
  assert(IsoTp_NextTxFrame(&tp, wrap_start, tx_frame, &tx_len));
  assert(IsoTp_PollTimeouts(&tp, wrap_start + 249u) == ISOTP_EVENT_NONE);
  assert(IsoTp_PollTimeouts(&tp, wrap_start + 250u) == ISOTP_EVENT_TX_ERROR);
  assert(!IsoTp_TxBusy(&tp));
}

static void TestClassicCan8ByteMode(void) {
  uint8_t host_rx[256];
  uint8_t dev_rx[256];
  IsoTp host;
  IsoTp dev;
  const IsoTpConfig classic_host_cfg = {
      host_rx, sizeof(host_rx), 0, 0, 250, 250, ISOTP_CLASSIC_FRAME_SIZE};
  const IsoTpConfig classic_dev_cfg = {
      dev_rx, sizeof(dev_rx), 2, 0, 250, 250, ISOTP_CLASSIC_FRAME_SIZE};
  IsoTp_Init(&host, &classic_host_cfg);
  IsoTp_Init(&dev, &classic_dev_cfg);

  /* 经典模式 1..7B 单帧走 8B SF，8..62B 必须切为 FF+CF（区别于 FD 扩展 SF）。
   */
  const uint8_t req_8b[8] = {'1', '2', '3', '4', '5', '6', '7', '8'};
  assert(IsoTp_Send(&host, req_8b, sizeof(req_8b)));
  uint8_t f[ISOTP_MAX_FRAME_SIZE];
  uint8_t flen = 0;
  assert(IsoTp_NextTxFrame(&host, 0, f, &flen) && flen == 8u &&
         (f[0] >> 4) == ISOTP_PCI_FF);
  assert(IsoTp_OnFrame(&dev, f, flen, 1) == ISOTP_EVENT_NONE);
  assert(IsoTp_NextTxFrame(&dev, 1, f, &flen) && flen == 8u &&
         (f[0] >> 4) == ISOTP_PCI_FC);
  assert(IsoTp_OnFrame(&host, f, flen, 2) == ISOTP_EVENT_NONE);
  assert(IsoTp_NextTxFrame(&host, 2, f, &flen) && flen == 8u &&
         (f[0] >> 4) == ISOTP_PCI_CF);
  assert(IsoTp_OnFrame(&dev, f, flen, 3) == ISOTP_EVENT_RX_COMPLETE);
  size_t rx_len = 0;
  const uint8_t* rx = IsoTp_RxData(&dev, &rx_len);
  assert(rx_len == 8u && memcmp(rx, req_8b, 8u) == 0);
  IsoTp_ConsumeRx(&dev);

  /* 经典模式拒绝任何 dlc > 8 的 FD 帧。 */
  const uint8_t fd_sf[12] = {0x00, 0x09, '1', '2', '3', '4',
                             '5',  '6',  '7', '8', '9', 0};
  assert(IsoTp_OnFrame(&dev, fd_sf, 12, 5) == ISOTP_EVENT_RX_ERROR);
}

int main(void) {
  TestSingleFrameAndErrors();
  TestMultiFrameVariants();
  TestStminDecodingAndPacing();
  TestCrossBlockStminPacing();
  TestFlowControlWaitAndOverflow();
  TestRxErrorsInterruptAndTimeoutWrap();
  TestClassicCan8ByteMode();
  return 0;
}
