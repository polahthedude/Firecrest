#pragma once
enum { ns_c_in = 1, ns_t_srv = 33, ns_s_an = 1 };
#define NS_MAXDNAME 1025
struct ns_msg {};
struct ns_rr {};
inline int ns_initparse(const unsigned char*, int, ns_msg*) { return -1; }
inline int ns_msg_count(ns_msg, int) { return 0; }
inline int ns_parserr(ns_msg*, int, int, ns_rr*) { return -1; }
inline int ns_rr_type(ns_rr) { return 0; }
inline int ns_rr_rdlen(ns_rr) { return 0; }
inline const unsigned char* ns_rr_rdata(ns_rr) { return nullptr; }
inline const unsigned char* ns_msg_base(ns_msg) { return nullptr; }
inline const unsigned char* ns_msg_end(ns_msg) { return nullptr; }
inline int dn_expand(const unsigned char*, const unsigned char*, const unsigned char*, char*, int) { return -1; }
