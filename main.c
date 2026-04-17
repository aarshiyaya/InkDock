#include "mongoose.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_SESSIONS 100
#define MAX_CLIENTS 50
#define MAX_DOCUMENT_SIZE 1048576
#define SESSION_EXPIRY 3600

// Hardcoded users
typedef struct { char username[64]; char password[64]; } User;
static User users[] = { {"alice","alice123"}, {"bob","bob123"}, {"charlie","charlie123"} };
static int user_count = 3;

// Sessions
typedef struct {
    char session_id[64];
    char username[64];
    time_t expires;
    int active;
} Session;

static Session sessions[MAX_SESSIONS];

// Document
typedef struct {
    char content[MAX_DOCUMENT_SIZE];
    int length;
} Document;

static Document document;

// Clients
typedef struct {
    struct mg_connection *conn;
    char session_id[64];
    char username[64];
    char color[8];
    int cursor_offset;
    int selection_start;
    int selection_end;
} Client;

static Client clients[MAX_CLIENTS];
static const char *user_colors[] = { "#FF6B6B","#4ECDC4","#45B7D1","#FFA07A","#98D8C8","#F7DC6F","#BB8FCE","#85C1E2","#F8B739","#52B788" };

// -------------------- UTILITIES --------------------
// Generate a cryptographically random session id from /dev/urandom.
// Falls back to time+rand only if /dev/urandom is unavailable.
void generate_session_id(char *out) {
    unsigned char rnd[16];
    FILE *f = fopen("/dev/urandom", "rb");
    if (f && fread(rnd, 1, sizeof(rnd), f) == sizeof(rnd)) {
        fclose(f);
        static const char hex[] = "0123456789abcdef";
        int p = 0;
        out[p++] = 's'; out[p++] = 'e'; out[p++] = 's'; out[p++] = 's'; out[p++] = '_';
        for (size_t i = 0; i < sizeof(rnd); i++) {
            out[p++] = hex[(rnd[i] >> 4) & 0xF];
            out[p++] = hex[rnd[i] & 0xF];
        }
        out[p] = '\0';
        return;
    }
    if (f) fclose(f);
    // Fallback (should not normally be reached)
    snprintf(out, 64, "sess_%ld_%d", (long)time(NULL), rand() % 10000);
}

// Validate that a session id string contains only expected characters.
// Used to prevent path-traversal-like tricks or weird chars in session_id.
static int is_valid_session_id(const char *s) {
    if (!s || !*s) return 0;
    for (int i = 0; s[i]; i++) {
        char ch = s[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_'))
            return 0;
        if (i >= 63) return 0;
    }
    return 1;
}

User* authenticate_user(const char *username,const char *password){
    for(int i=0;i<user_count;i++)
        if(strcmp(users[i].username,username)==0 && strcmp(users[i].password,password)==0)
            return &users[i];
    return NULL;
}

Session* find_session(const char *session_id){
    for(int i=0;i<MAX_SESSIONS;i++){
        if(sessions[i].active && strcmp(sessions[i].session_id,session_id)==0){
            if(time(NULL)<sessions[i].expires) return &sessions[i];
            else sessions[i].active=0;
        }
    }
    return NULL;
}

Session* create_session(const char *username){
    for(int i=0;i<MAX_SESSIONS;i++){
        if(!sessions[i].active){
            generate_session_id(sessions[i].session_id);
            strncpy(sessions[i].username,username,sizeof(sessions[i].username)-1);
            sessions[i].username[sizeof(sessions[i].username)-1]='\0';
            sessions[i].expires = time(NULL)+SESSION_EXPIRY;
            sessions[i].active=1;
            return &sessions[i];
        }
    }
    return NULL;
}

void delete_session(const char *session_id){
    for(int i=0;i<MAX_SESSIONS;i++)
        if(sessions[i].active && strcmp(sessions[i].session_id,session_id)==0)
            sessions[i].active=0;
}

// -------------------- CLIENT HANDLING --------------------
Client* add_client(struct mg_connection *conn,const char *session_id,const char *username){
    for(int i=0;i<MAX_CLIENTS;i++){
        if(clients[i].conn==NULL){
            clients[i].conn=conn;
            strncpy(clients[i].session_id,session_id,sizeof(clients[i].session_id)-1);
            clients[i].session_id[sizeof(clients[i].session_id)-1]='\0';
            strncpy(clients[i].username,username,sizeof(clients[i].username)-1);
            clients[i].username[sizeof(clients[i].username)-1]='\0';
            strncpy(clients[i].color,user_colors[i%10],sizeof(clients[i].color)-1);
            clients[i].color[sizeof(clients[i].color)-1]='\0';
            clients[i].cursor_offset=0;
            clients[i].selection_start=0;
            clients[i].selection_end=0;
            return &clients[i];
        }
    }
    return NULL;
}

void remove_client(struct mg_connection *conn){
    for(int i=0;i<MAX_CLIENTS;i++)
        if(clients[i].conn==conn) clients[i].conn=NULL;
}

Client* find_client(struct mg_connection *conn){
    for(int i=0;i<MAX_CLIENTS;i++)
        if(clients[i].conn==conn) return &clients[i];
    return NULL;
}

// -------------------- JSON ESCAPING --------------------
void escape_json_string(const char *input,char *output,int max_len){
    int j=0;
    for(int i=0;input[i]!='\0' && j<max_len-2;i++){
        if(input[i]=='"'||input[i]=='\\') output[j++]='\\';
        if(input[i]=='\n'){output[j++]='\\'; output[j++]='n';}
        else if(input[i]=='\r'){output[j++]='\\'; output[j++]='r';}
        else if(input[i]=='\t'){output[j++]='\\'; output[j++]='t';}
        else output[j++]=input[i];
    }
    output[j]='\0';
}

void unescape_json_string(const char *input,char *output,int max_len){
    int j=0;
    for(int i=0;input[i]!='\0' && j<max_len-1;i++){
        if(input[i]=='\\' && input[i+1]!='\0'){
            i++;
            if(input[i]=='n') output[j++]='\n';
            else if(input[i]=='r') output[j++]='\r';
            else if(input[i]=='t') output[j++]='\t';
            else if(input[i]=='"') output[j++]='"';
            else if(input[i]=='\\') output[j++]='\\';
            else output[j++]=input[i];
        }else output[j++]=input[i];
    }
    output[j]='\0';
}

// -------------------- SIMPLE JSON PARSERS --------------------
int parse_json_string(const char *json, const char *key, char *buf, int buf_len) {
    char *found = strstr(json, key);
    if (!found) return -1;
    found = strchr(found, ':');
    if (!found) return -1;
    // Skip whitespace and any quotes
    found++;
    while (*found == ' ' || *found == '\"') found++;
    char *end = strchr(found, '\"');
    if (!end) return -1;
    int len = end - found;
    if (len >= buf_len) len = buf_len - 1;
    strncpy(buf, found, len);
    buf[len] = '\0';
    return len;
}

int parse_json_int(const char *json,const char *key,int *val){
    char search[128]; snprintf(search,sizeof(search),"\"%s\":",key);
    const char *start=strstr(json,search); if(!start) return -1;
    start=strchr(start,':'); if(!start) return -1; start++;
    while(*start==' '||*start=='\t') start++;
    *val=atoi(start); return 0;
}

// -------------------- BROADCAST --------------------
void broadcast_message(struct mg_connection *exclude,const char *msg,size_t len){
    for(int i=0;i<MAX_CLIENTS;i++)
        if(clients[i].conn!=NULL && clients[i].conn!=exclude)
            mg_send_websocket_frame(clients[i].conn,WEBSOCKET_OP_TEXT,msg,len);
}

void send_user_list_to_all(){
    char buf[8192];
    int offset = snprintf(buf, sizeof(buf), "{\"type\":\"users\",\"users\":[");
    int first = 1;
    for (int i = 0; i < MAX_CLIENTS && offset < (int)sizeof(buf); i++) {
        if (clients[i].conn != NULL) {
            int remaining = (int)sizeof(buf) - offset;
            int n;
            if (!first) {
                n = snprintf(buf + offset, remaining, ",");
                if (n < 0 || n >= remaining) break;
                offset += n;
                remaining = (int)sizeof(buf) - offset;
            }
            // Usernames come from our fixed user table and colors are
            // static strings, so direct interpolation is safe here.
            n = snprintf(buf + offset, remaining,
                         "{\"username\":\"%s\",\"color\":\"%s\"}",
                         clients[i].username, clients[i].color);
            if (n < 0 || n >= remaining) break;
            offset += n;
            first = 0;
        }
    }
    int remaining = (int)sizeof(buf) - offset;
    if (remaining > 2) {
        int n = snprintf(buf + offset, remaining, "]}");
        if (n > 0 && n < remaining) offset += n;
    }
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i].conn != NULL)
            mg_send_websocket_frame(clients[i].conn, WEBSOCKET_OP_TEXT, buf, offset);
}

// -------------------- HANDLERS --------------------
static void handle_login(struct mg_connection *c, struct http_message *hm){
    char username[64]={0},password[64]={0};
    char body[4096]; snprintf(body,sizeof(body),"%.*s",(int)hm->body.len,hm->body.p);

    if(parse_json_string(body,"username",username,sizeof(username))<0 ||
       parse_json_string(body,"password",password,sizeof(password))<0){
        mg_printf(c,"HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\n\r\n"
                     "{\"success\":false,\"error\":\"Invalid request\"}");
        c->flags|=MG_F_SEND_AND_CLOSE; return;
    }

    User *user=authenticate_user(username,password);
    if(user){
        Session *sess=create_session(user->username);
        if(sess)
            mg_printf(c,"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n"
                     "{\"success\":true,\"session_id\":\"%s\",\"username\":\"%s\"}",
                     sess->session_id,sess->username);
        else
            mg_printf(c,"HTTP/1.1 500 Internal Server Error\r\nContent-Type: application/json\r\n\r\n"
                     "{\"success\":false,\"error\":\"Server full\"}");
    }else{
        mg_printf(c,"HTTP/1.1 401 Unauthorized\r\nContent-Type: application/json\r\n\r\n"
                     "{\"success\":false,\"error\":\"Invalid credentials\"}");
    }
    c->flags|=MG_F_SEND_AND_CLOSE;
}

static void handle_logout(struct mg_connection *c, struct http_message *hm){
    char session_id[64]={0},body[1024];
    snprintf(body,sizeof(body),"%.*s",(int)hm->body.len,hm->body.p);
    parse_json_string(body,"session_id",session_id,sizeof(session_id));
    if(strlen(session_id)>0) delete_session(session_id);
    mg_printf(c,"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n{\"success\":true}");
    c->flags|=MG_F_SEND_AND_CLOSE;
}

static void handle_verify(struct mg_connection *c, struct http_message *hm){
    char session_id[64]={0}; char query[256];
    snprintf(query,sizeof(query),"%.*s",(int)hm->query_string.len,hm->query_string.p);
    const char *sid_start=strstr(query,"session_id=");
    if(sid_start){ sid_start+=11; const char *sid_end=strchr(sid_start,'&'); int len=sid_end?(sid_end-sid_start):(int)strlen(sid_start);
        if(len>63) len=63; strncpy(session_id,sid_start,len); session_id[len]='\0'; }
    Session *sess = is_valid_session_id(session_id) ? find_session(session_id) : NULL;
    if(sess)
        mg_printf(c,"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n{\"valid\":true,\"username\":\"%s\"}",sess->username);
    else
        mg_printf(c,"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n{\"valid\":false}");
    c->flags|=MG_F_SEND_AND_CLOSE;
}

// -------------------- WEBSOCKET --------------------
// Heap-allocated scratch buffers used by handle_ws. Using static storage
// avoids putting large (> 1 MB) buffers on the stack, which would risk a
// stack overflow on constrained systems.
static char ws_msg_buf[MAX_DOCUMENT_SIZE];
static char ws_temp_buf[MAX_DOCUMENT_SIZE];
static char ws_escaped_buf[MAX_DOCUMENT_SIZE * 2 + 16];
static char ws_frame_buf[MAX_DOCUMENT_SIZE * 2 + 256];

static void handle_ws(struct mg_connection *c, struct websocket_message *wm){
    Client *client=find_client(c);
    // Truncate oversized frames defensively.
    size_t copy_len = wm->size < sizeof(ws_msg_buf) - 1 ? wm->size : sizeof(ws_msg_buf) - 1;
    memcpy(ws_msg_buf, wm->data, copy_len);
    ws_msg_buf[copy_len] = '\0';
    char *msg = ws_msg_buf;
    char type[32] = {0};
    parse_json_string(msg, "type", type, sizeof(type));

    if(strcmp(type,"auth")==0){
        char session_id[64] = {0};
        parse_json_string(msg, "session_id", session_id, sizeof(session_id));
        Session *sess = is_valid_session_id(session_id) ? find_session(session_id) : NULL;
        if(sess){
            Client *new_client=add_client(c,sess->session_id,sess->username);
            if(new_client){
                escape_json_string(document.content, ws_escaped_buf, (int)sizeof(ws_escaped_buf));
                int len = snprintf(ws_frame_buf, sizeof(ws_frame_buf),
                                   "{\"type\":\"init\",\"content\":\"%s\",\"color\":\"%s\"}",
                                   ws_escaped_buf, new_client->color);
                if (len > 0) {
                    if (len >= (int)sizeof(ws_frame_buf)) len = (int)sizeof(ws_frame_buf) - 1;
                    mg_send_websocket_frame(c, WEBSOCKET_OP_TEXT, ws_frame_buf, len);
                }
                send_user_list_to_all();
            }
        }
    }
    else if(client){
        if(strcmp(type,"update")==0){
            const char *content_start=strstr(msg,"\"content\":\"");
            if(content_start){
                content_start+=11; int pos=0;
                // Walk the JSON string payload, stopping at the first
                // unescaped closing quote. Note the first character (i==0)
                // is by construction right after the opening quote, so
                // treat it as unescaped without peeking to i-1.
                for(int i=0; content_start[i] != '\0' && pos < MAX_DOCUMENT_SIZE - 1; i++){
                    if (content_start[i] == '"' && (i == 0 || content_start[i-1] != '\\')) break;
                    ws_temp_buf[pos++] = content_start[i];
                }
                ws_temp_buf[pos] = '\0';
                unescape_json_string(ws_temp_buf, document.content, sizeof(document.content));
                document.length = strlen(document.content);
            }
            broadcast_message(c, msg, strlen(msg));
        }
        else if(strcmp(type,"cursor")==0){
            int offset=0; parse_json_int(msg,"offset",&offset);
            client->cursor_offset=offset;
            char buf[512];
            int len = snprintf(buf, sizeof(buf),
                "{\"type\":\"cursor\",\"username\":\"%s\",\"color\":\"%s\",\"offset\":%d}",
                client->username, client->color, offset);
            if (len > 0 && len < (int)sizeof(buf))
                broadcast_message(c, buf, len);
        }
        else if(strcmp(type,"selection")==0){
            int start=0,end=0; parse_json_int(msg,"start",&start); parse_json_int(msg,"end",&end);
            client->selection_start=start; client->selection_end=end;
            char buf[512];
            int len = snprintf(buf, sizeof(buf),
                "{\"type\":\"selection\",\"username\":\"%s\",\"color\":\"%s\",\"start\":%d,\"end\":%d}",
                client->username, client->color, start, end);
            if (len > 0 && len < (int)sizeof(buf))
                broadcast_message(c, buf, len);
        }
        else if(strcmp(type,"chat")==0){
            char message[1024] = {0};
            parse_json_string(msg, "message", message, sizeof(message));
            // Escape the chat message before embedding it in the JSON
            // response so that a malicious user cannot break out of the
            // string and inject arbitrary fields / control characters.
            char escaped[2048];
            escape_json_string(message, escaped, (int)sizeof(escaped));
            char buf[2560];
            int len = snprintf(buf, sizeof(buf),
                "{\"type\":\"chat\",\"username\":\"%s\",\"color\":\"%s\",\"message\":\"%s\"}",
                client->username, client->color, escaped);
            if (len > 0 && len < (int)sizeof(buf))
                broadcast_message(NULL, buf, len);
        }
    }
}

// Serve a single file from disk, avoiding mg_serve_http's default behavior
// of exposing the entire working directory (which would leak main.c,
// mongoose.c, the Makefile, etc.).
static void serve_index_html(struct mg_connection *c) {
    FILE *f = fopen("index.html", "rb");
    if (!f) {
        mg_printf(c,
            "HTTP/1.1 404 Not Found\r\nContent-Type: text/plain\r\n"
            "Content-Length: 9\r\n\r\nNot Found");
        c->flags |= MG_F_SEND_AND_CLOSE;
        return;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) sz = 0;
    mg_printf(c,
        "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\n"
        "Content-Length: %ld\r\n\r\n", sz);
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        mg_send(c, buf, (int)n);
    }
    fclose(f);
    c->flags |= MG_F_SEND_AND_CLOSE;
}

// -------------------- EVENT HANDLER --------------------
static void ev_handler(struct mg_connection *c,int ev,void *ev_data){
    if(ev==MG_EV_HTTP_REQUEST){
        struct http_message *hm=(struct http_message*)ev_data;
        if(mg_vcmp(&hm->uri,"/api/login")==0) handle_login(c,hm);
        else if(mg_vcmp(&hm->uri,"/api/logout")==0) handle_logout(c,hm);
        else if(mg_vcmp(&hm->uri,"/api/verify")==0) handle_verify(c,hm);
        else if(mg_vcmp(&hm->uri,"/")==0 || mg_vcmp(&hm->uri,"/index.html")==0) serve_index_html(c);
        else {
            // Refuse to serve any other path. This prevents the Mongoose
            // default static-file handler from exposing source files like
            // main.c, mongoose.c, or the Makefile.
            mg_printf(c,
                "HTTP/1.1 404 Not Found\r\nContent-Type: text/plain\r\n"
                "Content-Length: 9\r\n\r\nNot Found");
            c->flags |= MG_F_SEND_AND_CLOSE;
        }
    }
    else if(ev==MG_EV_WEBSOCKET_FRAME) handle_ws(c,(struct websocket_message*)ev_data);
    else if(ev==MG_EV_CLOSE){ if(c->flags & MG_F_IS_WEBSOCKET){ remove_client(c); send_user_list_to_all(); }}
}

// -------------------- MAIN --------------------
int main(void){
    struct mg_mgr mgr; struct mg_connection *nc;
    srand(time(NULL));
    memset(sessions,0,sizeof(sessions)); memset(clients,0,sizeof(clients));
    memset(&document,0,sizeof(document)); strcpy(document.content,"Welcome to Collaborative Editor!"); document.length=strlen(document.content);

    mg_mgr_init(&mgr,NULL);
    nc=mg_bind(&mgr,"8000",ev_handler);
    mg_set_protocol_http_websocket(nc);

    printf("Collaborative Editor Server started at http://localhost:8000\nDemo accounts: alice/alice123 bob/bob123 charlie/charlie123\n");

    for(;;) mg_mgr_poll(&mgr,1000);
    mg_mgr_free(&mgr);
    return 0;
}
