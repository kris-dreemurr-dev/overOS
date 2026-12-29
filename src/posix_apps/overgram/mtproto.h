#ifndef MTPROTO_H
#define MTPROTO_H

#include <stdint.h>
#include <stddef.h>

typedef struct {
    int      sock;
    int      dc_id;
    int      has_auth_key;
    uint8_t  auth_key[256];
    uint64_t auth_key_id;
    uint64_t server_salt;
    uint64_t session_id;
    int64_t  time_offset;
    int64_t  last_msg_id;
    int32_t  seq_no;
    int      inited_layer;
    char     proxy_host[64];
    int      proxy_port;
    char     last_err[128];
} mt_ctx_t;

typedef struct {
    int64_t id;
    int64_t access_hash;
    int     peer_type; // 1=user, 2=chat, 3=channel
    char    title[64];
    char    last_msg[96];
} tg_dialog_t;

typedef struct {
    int32_t id;
    int     is_out;
    char    text[160];
} tg_msg_t;

void mt_init(mt_ctx_t* c, int dc_id);
void mt_set_proxy(mt_ctx_t* c, const char* host_port);
void mt_close(mt_ctx_t* c);
int  mt_connect(mt_ctx_t* c, int dc_id);
int  mt_handshake(mt_ctx_t* c);

// QR-авторизация:
//   1 = получен QR-токен (out_url = "tg://login?token=...")
//   2 = авторизация успешна! (out_user = имя пользователя)
//   3 = требуется 2FA пароль (SESSION_PASSWORD_NEEDED)
//  <0 = ошибка (описание в c->last_err)
int  mt_qr_step(mt_ctx_t* c, int32_t api_id, const char* api_hash,
                char* out_url, size_t url_cap, char* out_user, size_t user_cap);

// Вход по номеру телефона:
//   mt_send_code: 0 = код отправлен (out_hash заполнен), <0 = ошибка
//   mt_sign_in:   2 = вход успешен, 3 = нужен 2FA пароль, <0 = ошибка
int  mt_send_code(mt_ctx_t* c, int32_t api_id, const char* api_hash,
                  const char* phone, char* out_hash, size_t hash_cap);
int  mt_sign_in(mt_ctx_t* c, const char* phone, const char* phone_code_hash,
                const char* code, char* out_user, size_t user_cap);

// Сохранить/загрузить сессию (auth_key + dc_id + server_salt)
int  mt_save_session(const mt_ctx_t* c, const char* path);
int  mt_load_session(mt_ctx_t* c, const char* path);

// Проверить живую сессию (users.getUsers([inputUserSelf]))
int  mt_get_me(mt_ctx_t* c, int32_t api_id, char* out_user, size_t user_cap);

// Получить список диалогов (messages.getDialogs)
int  mt_get_dialogs(mt_ctx_t* c, tg_dialog_t* out, int max_out);

// Получить историю сообщений диалога (messages.getHistory)
int  mt_get_history(mt_ctx_t* c, const tg_dialog_t* d, tg_msg_t* out, int max_out);

// Отправить текстовое сообщение в выбранный диалог
int  mt_send_message(mt_ctx_t* c, const tg_dialog_t* d, const char* text);

#endif
