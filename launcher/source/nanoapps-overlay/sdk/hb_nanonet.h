/*
 * hb_nanonet.h — find or load NanoNET (github.com/NGF-ME/NanoNET, Apache-2.0;
 * its binaries link btstack: non-commercial use only), the Bluetooth PAN
 * service that pairs with phones itself (inquiry, SSP, link keys), which the
 * iPod's own stack will not do. Same validation as NanoNET's
 * client/nanonet_client.c, without its platform libc.
 *
 *   hb_nanonet_present()  the service image is installed (cheap, no load)
 *   hb_nanonet_find()     the running instance, or NULL (never loads it)
 *   hb_nanonet_connect()  find, else load /Library/NanoNet/nanonet.hbapp
 *
 * Call from the UI task. The service keeps running after the app exits.
 */
#ifndef HB_NANONET_H
#define HB_NANONET_H

#include "nanonet.h"

int            hb_nanonet_present(void);
nanonet_api_t *hb_nanonet_find(void);
nanonet_api_t *hb_nanonet_connect(const char **err);

#endif
