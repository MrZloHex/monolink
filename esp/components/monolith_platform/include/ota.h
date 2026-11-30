#ifndef __OTA_H__
#define __OTA_H__

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "network.h"

/*
 * Firmware replaced over the bus, and rolled back if the new one is not
 * heard from.
 *
 *   DO:OTA:<url>  an image, signed with the key that signed this one, fetched
 *                 from http://, written to the other app partition. The
 *                 signature is checked by esp_ota_end (ESP-IDF's signed apps
 *                 without hardware secure boot): the trusted key is the one in
 *                 the running app's own signature block. An image anyone else
 *                 signed, or nobody, never becomes bootable.
 *
 * The image must also be for this board: one key signs every board's images,
 * so the project name in its descriptor has to be the running image's, else
 * FAILED.PROJECT, before anything is written. And it must be strictly newer
 * than the running one (a release bumps PROJECT_VER).
 *
 * The OTA property says where it is: IDLE, DOWNLOADING.<pct>, VERIFYING,
 * REBOOTING, FAILED.<REASON>.
 *
 * A URL is a frame argument: never logged.
 */

/* Where PUBs of the OTA property go. NULL: network_publish on the Network ota_init was given. */
typedef void (*ota_notify_fn)(const char *noun, const char *value);

/*
 * What a board has to say about when an update may run. All optional.
 *
 *   begin          the update is accepted (url fine, image confirmed, none
 *                  running): 0 lets it go ahead, anything else refuses it, and
 *                  ota_start returns OTA_E_REFUSED with that number. A printer
 *                  refuses while a printout is held or queued, and keeps
 *                  printouts out from here on; raport while its display board
 *                  is being flashed.
 *   before_commit  the image is downloaded whole and not yet committed: NULL
 *                  goes on, a reason (upper case, [A-Z0-9_]) fails the update
 *                  with it and nothing is replaced. A supply switches its
 *                  output off here.
 *   end            the update ended without a restart (failed, or its task
 *                  could not start): undo what begin did. Never called when the
 *                  board restarts.
 */
typedef struct
{
    int          (*begin)(void);
    const char * (*before_commit)(void);
    void         (*end)(void);
} ota_hooks_t;

/*
 * At boot, before the network task. Also arms the rollback: if the running
 * image is one that has not yet proved itself (ESP_OTA_IMG_PENDING_VERIFY), it
 * must reach the hub within mp_board()->ota_confirm_s or the previous one
 * comes back. A crash or reset before that rolls back through the bootloader.
 * mp_board_set comes first. notify and hooks may be NULL.
 */
void ota_init(Network *net, ota_notify_fn notify, const ota_hooks_t *hooks);

/* The network task has connected and registered: the running image is good. */
void ota_hub_confirmed(void);

typedef enum
{
    OTA_OK = 0,
    OTA_E_URL,       /* ERR:ARG       */
    OTA_E_BUSY,      /* ERR:BUSY      an update is already running */
    OTA_E_REFUSED,   /* the board's begin hook said no: its number is in *refusal */
    OTA_E_UNCONFIRMED, /* ERR:STATE:UNCONFIRMED  the running image has not proved itself yet */
    OTA_E_INTERNAL,  /* no memory for the task */
} ota_rc_t;

/* Starts the download in a task of its own and returns at once. refusal may be NULL. */
ota_rc_t ota_start(const char *url, int *refusal);

/* The OTA property's current value. */
void ota_state(char *out, size_t cap);

/* An update is downloading or being installed. */
bool ota_busy(void);

/* The running image is not awaiting confirmation: it reached the hub (or was never an update). */
bool ota_confirmed(void);

#endif /* __OTA_H__ */
