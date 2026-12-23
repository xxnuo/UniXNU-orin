/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Minimal AWDL no-op stubs so driver-agnostic nw_mainline.c links cleanly on
 * Rtw89Wifi without pulling WCN7850-specific WMI AWDL code. */
#include "nw_abi.h"
#include "nw_awdl_bridge.h"
#include "nw_p2p_awdl.h"
#include <string.h>

void nw_awdl_bridge_init(void) {}
void nw_awdl_bridge_drain_scan_events(void) {}
void nw_awdl_bridge_preempt_roc(unsigned reason) { (void)reason; }
void nw_awdl_bridge_quiesce_p2p_device(unsigned reason) { (void)reason; }
void nw_awdl_bridge_step(void) {}
unsigned nw_awdl_bridge_next_wait_ms(unsigned maximum) { return maximum; }
int nw_awdl_bridge_pending(void) { return 0; }
void nw_awdl_bridge_shutdown(void) {}
void nw_awdl_bridge_notify_country(const char cc[2]) { (void)cc; }
void nw_awdl_bridge_radio_off(void) {}
int nw_awdl_bridge_is_active(void) { return 0; }
int nw_awdl_diag_rxcfg(int set, int value) { (void)set; (void)value; return 0; }

void nw_wifi_awdl_set_events(const struct nw_wifi_awdl_events *ev) { (void)ev; }
int nw_wifi_awdl_configure(int enable, uint32_t oper_mode, const uint8_t *mac_override) {
  (void)enable; (void)oper_mode; (void)mac_override; return -95; /* -EOPNOTSUPP */
}
int nw_wifi_awdl_tx(const uint8_t *eth, size_t len) { (void)eth; (void)len; return -95; }
void nw_wifi_awdl_status_get(struct nw_wifi_awdl_status *out) { if (out) memset(out, 0, sizeof(*out)); }
int nw_wifi_awdl_set_chanseq(const uint16_t *freqs_mhz, size_t count) { (void)freqs_mhz; (void)count; return -95; }
void nw_wifi_awdl_sleep_quiesce(void) {}
int nw_wifi_awdl_tx_action(const uint8_t *dst_mac, uint32_t freq_mhz, const uint8_t *action_body, size_t len) {
  (void)dst_mac; (void)freq_mhz; (void)action_body; (void)len; return -95;
}
int nw_wifi_awdl_set_service_tlvs(const uint8_t *tlvs, size_t len) { (void)tlvs; (void)len; return -95; }
void nw_awdl_set_offchan_tx_params(uint32_t dw0, uint32_t dw1) { (void)dw0; (void)dw1; }
int nw_awdl_get_offchan_tx_params(uint32_t *dw0, uint32_t *dw1) {
  if (dw0) *dw0 = 0; if (dw1) *dw1 = 0; return 0;
}
void nw_awdl_set_dp_mode(uint32_t mode) { (void)mode; }
uint32_t nw_awdl_get_dp_mode(void) { return 0; }
void nw_awdl_get_dp_stats(struct nw_awdl_dp_stats *out) { if (out) memset(out, 0, sizeof(*out)); }

int nw_vdev_table_init(struct nw_vdev_table *t, const uint8_t primary_mac[6], uint8_t pdev_id) {
  (void)primary_mac; (void)pdev_id;
  if (t) memset(t, 0, sizeof(*t));
  return 0;
}
void nw_vdev_set_primary_state(struct nw_vdev_table *table, bool started, uint32_t home_freq_mhz) {
  (void)table; (void)started; (void)home_freq_mhz;
}
void nw_roc_init(struct nw_roc_engine *roc, const struct nw_roc_ops *ops, void *ctx) {
  (void)ops; (void)ctx;
  if (roc) memset(roc, 0, sizeof(*roc));
}
uint32_t nw_roc_tick(struct nw_roc_engine *roc, uint64_t now_ms) {
  (void)roc; (void)now_ms; return 0u;
}
uint32_t nw_roc_next_wait_ms(const struct nw_roc_engine *roc, uint64_t now_ms) {
  (void)roc; (void)now_ms; return 0xffffffffu;
}
int nw_roc_preempt(struct nw_roc_engine *roc, enum nw_roc_end_reason reason) {
  (void)roc; (void)reason; return 0;
}
void nw_awdl_rx_hook_unbind(struct nw_awdl_rx_ring *ring) { (void)ring; }
enum nw_roc_end_reason nw_p2p_coex_preempt_reason(const struct nw_sta_coex_state *c) {
  (void)c; return NW_ROC_END_NONE;
}
