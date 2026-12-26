# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Writes the target table: cd tools && VRC_EXE=.../VRC.exe python3 gentargets.py ../native/targets.c"""
import os,sys; sys.path.insert(0,os.path.dirname(os.path.abspath(__file__)))
from sig import sig
def P(va): return ' '.join('%02X'%b if m else '??' for b,m in sig(va))
H=[ # name, va, detour, original
('get_string',0x520a30,'d_get_string','o_get_string'),('get_int',0x520720,'d_get_int','o_get_int'),
('set_string',0x532220,'d_set_string','o_set_string'),('set_int',0x532170,'d_set_int','o_set_int'),
('set_dirty',0x531ee0,'d_set_dirty','o_set_dirty'),
('token',0x509980,'d_token',None),('server_list',0x50d5a0,'d_server_list',None),('version_check',0x5097f0,'d_version_check',None),
('connect_dialog',0x4a4b20,'d_connect_dialog','o_connect_dialog'),('title',0x4c04c0,'d_title','o_title'),('chooser',0x455a80,'d_chooser','o_chooser'),
('radio_text',0x5132d0,'d_radio_text','o_radio_text'),('purge_aircraft',0x467e30,'d_purge',None),('purge_controllers',0x497000,'d_purge',None),
('connect',0x440e10,'d_connect',None),('disconnect',0x440d50,'d_disconnect',None),('wire',0x445060,'d_wire',None),
('amend',0x440710,'d_amend',None),('ho_accept',0x440780,'d_ho_accept',None),('ho_cancel',0x4407f0,'d_ho_cancel',None),
('newinfo',0x440ff0,'d_newinfo',None),('strip',0x441060,'d_strip',None),('query',0x441180,'d_query',None),
('own_position',0x441460,'d_own_position',None),('relief',0x4414f0,'d_relief',None),('help',0x4415b0,'d_help',None),
('reply',0x441600,'d_reply',None),('atis',0x441940,'d_atis',None),('ping',0x441a70,'d_ping',None),
('freq_text',0x441b00,'d_freq_text',None),('centre',0x441bb0,'d_centre',None),('shared',0x441c10,'d_shared',None),
('identify',0x441ca0,'d_identify',None),('track',0x441d20,'d_track',None),('ver',0x441e00,'d_ver',None)]
X=[ # found by the text they send
('ho_request',0x441140,'d_ho_request',r'$HO%s:%s:%s\r\n'),('ob',0x440c30,'d_ob',r'$OB%s:%s\r\n'),
('kill',0x440d10,'d_kill',r'$!!%s:%s:%s\r\n'),('metar',0x441100,'d_metar',r'$AX%s:SERVER:METAR:%s\r\n'),
('plane_request',0x4413c0,'d_plane_request',r'#SB%s:%s:PIR\r\n'),('text',0x441ce0,'d_text',r'#TM%s:%s:%s\r\n')]
# is a row's button in: the two differ in the list they look into
ROW='8B 41 %s 8B 51 %s 2B C2 56 8B 74 24 08 C1 F8 02 3B F0 72 06 32 C0 5E C2 04 00 FF 34 B2 FF 71 04 FF 15 ?? ?? ?? ?? 85 C0 5E 0F 95 C0 C2 04 00'
HEAD='8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00'
o=['/* SPDX-FileCopyrightText: 2026 Reese Norris */','/* SPDX-License-Identifier: MIT */',
'/* Written by tools/gentargets.py from the 1.3.0 program; checked by tools/check.sh. */','#include "vrc.h"','','/* A pass needs a place for its original; these two are never called, whatever happens. */','static oan_fn o_never;','']
# Gates and passes (client.h). A gate: what replaces it once the adapter is off; REAL: it does harmless things too, and
# both the detour and the refusal let those through by the real function.
REFUSE={'token': 'r_token', 'server_list': 'r_server_list', 'version_check': 'r_version_check', 'connect_dialog': 'r_connect_dialog', 'connect': 'r_connect', 'disconnect': 'r_si', 'wire': 'r_wire', 'amend': 'r_amend', 'ho_accept': 'r_sss', 'ho_cancel': 'r_sss', 'newinfo': 'r_s', 'strip': 'r_strip', 'query': 'r_sis', 'own_position': 'r_own', 'relief': 'r_si', 'help': 'r_sis', 'reply': 'r_siss', 'atis': 'r_atis', 'ping': 'r_ss', 'freq_text': 'r_freq_text', 'centre': 'r_centre', 'shared': 'r_shared', 'identify': 'r_ss', 'track': 'r_track', 'ver': 'r_ss', 'ho_request': 'r_sss', 'ob': 'r_ss', 'kill': 'r_sss', 'metar': 'r_ss', 'plane_request': 'r_ss', 'text': 'r_sss', 'getaddrinfo': 'r_getaddrinfo', 'gethostbyname': 'r_gethostbyname', 'ws_connect': 'r_ws_connect', 'ws_sendto': 'r_ws_sendto', 'get_string': 'r_get_string', 'get_int': 'r_get_int', 'set_string': 'r_set_string', 'set_int': 'r_set_int'}
REAL=['get_string', 'get_int', 'set_string', 'set_int', 'gethostbyname', 'ws_connect', 'ws_sendto']
PASS=['set_dirty', 'title', 'chooser', 'radio_text', 'purge_aircraft', 'purge_controllers']
def kind(name,hook,orig):
    if hook=='OAN_HOOK_NONE': return 'NULL, 0, NULL, NULL'
    if name in PASS: return '%s, OAN_PASS, NULL, NULL'%orig
    r='(oan_fn)'+REFUSE[name]
    if name in REAL: return 'NULL, OAN_GATE, %s, %s'%(r,orig)
    return '%s, OAN_GATE, %s, NULL'%('NULL' if orig.endswith('o_never') else orig,r)
# What the user and the log see when something is wrong with a target: plain words, nothing from inside the client.
PLAIN={'get_string': 'saved text setting', 'get_int': 'saved number setting', 'set_string': 'saving a text setting', 'set_int': 'saving a number setting', 'set_dirty': 'settings changed', 'token': 'login', 'server_list': 'list of servers', 'version_check': 'update check', 'connect_dialog': 'connect window', 'title': 'window title', 'chooser': 'choice of a profile', 'radio_text': 'typed radio text', 'purge_aircraft': 'removing aircraft', 'purge_controllers': 'removing controllers', 'connect': 'connect', 'disconnect': 'disconnect', 'wire': 'sending', 'amend': 'flight plan change', 'ho_accept': 'accepting a handoff', 'ho_cancel': 'refusing a handoff', 'newinfo': 'new ATIS notice', 'strip': 'flight strip', 'query': 'questions to others', 'own_position': 'own position', 'relief': 'asking for relief', 'help': 'asking for help', 'reply': 'answers to others', 'atis': 'own ATIS', 'ping': 'ping', 'freq_text': 'radio text', 'centre': 'second centre of range', 'shared': 'shared aircraft data', 'identify': 'greeting controllers', 'track': 'tracking', 'ver': 'version of others', 'ho_request': 'offering a handoff', 'ob': 'text to observers', 'kill': 'removing a user', 'metar': 'weather report', 'plane_request': 'aircraft types', 'text': 'private text', 'all_titles': 'all window titles', 'assign': 'copying text', 'delete': 'freeing text', 'position_cb': 'aircraft position', 'manager': 'connection state', 'main': 'main window', 'comms': 'Communications window', 'settings': 'settings', 'row_rx': 'RX of a frequency', 'row_tx': 'TX of a frequency', 'getaddrinfo': 'looking up an address', 'gethostbyname': 'looking up a computer', 'ws_connect': 'outside connection', 'ws_sendto': 'outside message'}
assert len(set(PLAIN.values()))==len(PLAIN)
S=[];T=[]
def tgt(name,steps,expect,where,hook,det,orig):
    S.append('static const oan_step s_%s[] = {%s, {OAN_S_END, NULL, 0}};'%(name,', '.join(steps)))
    T.append('    {"%s", NULL, 0, s_%s, "%s", %s, %s, %s, %s},'%(PLAIN[name],name,expect,where,hook,det,kind(name,hook,orig)))
for n,va,det,orig in H:
    p=P(va); tgt(n,['{OAN_S_CODE, "%s", 0}'%p],p,'NULL','OAN_HOOK_INLINE','(oan_fn)'+det,'(void *)&'+(orig or 'o_never'))
for n,va,det,txt in X:
    tgt(n,['{OAN_S_STRING, "%s", 0}'%txt,'{OAN_S_XREF, NULL, 0}','{OAN_S_BACK, "CC %s", 40}'%HEAD,'{OAN_S_ADD, NULL, 1}'],HEAD,'NULL','OAN_HOOK_INLINE','(oan_fn)'+det,'(void *)&o_never')
def f(n,steps,exp,where): tgt(n,steps,exp,where,'OAN_HOOK_NONE','NULL','NULL')
p=P(0x4cae40); f('all_titles',['{OAN_S_CODE, "%s", 0}'%p],p,'(void *)&f_all_titles')
p=P(0x433340); f('assign',['{OAN_S_CODE, "%s", 0}'%p],p,'(void *)&f_assign')
f('delete',['{OAN_S_ANCHOR, "saving a text setting", 0}','{OAN_S_FWD, "51 52 E8", 200}','{OAN_S_ADD, NULL, 3}','{OAN_S_REL32, NULL, 0}'],'E9','(void *)&f_delete')
p=P(0x50fd70); f('position_cb',['{OAN_S_CODE, "%s", 0}'%p],p,'NULL')
T.append('#define ANY4 "?? ?? ?? 0?"')
f('manager',['{OAN_S_ANCHOR, "aircraft position", 0}','{OAN_S_ADD, NULL, 2}','{OAN_S_PTR, NULL, 0}'],'00 00 00 00','(void *)&p_manager')
f('main',['{OAN_S_ANCHOR, "settings changed", 0}','{OAN_S_ADD, NULL, 9}','{OAN_S_PTR, NULL, 0}'],'00 00 00 00','(void *)&p_main')
f('comms',['{OAN_S_ANCHOR, "typed radio text", 0}','{OAN_S_ADD, NULL, 0x4b}','{OAN_S_PTR, NULL, 0}'],'00 00 00 00','(void *)&p_comms')
f('settings',['{OAN_S_ANCHOR, "window title", 0}','{OAN_S_ADD, NULL, 0xbc}','{OAN_S_PTR, NULL, 0}'],'00 00 00 00','(void *)&p_settings')
for n,va in ('row_rx',0x48e650),('row_tx',0x48e850):
    p=ROW%(('6C','68') if n=='row_rx' else ('60','5C')); f(n,['{OAN_S_CODE, "%s", 0}'%p],p,'(void *)&f_'+n)
T.remove('#define ANY4 "?? ?? ?? 0?"')
def imp(n,sym,det,orig):
    S.append('static const oan_step s_%s[] = {{OAN_S_IMPORT, "%s", 0}, {OAN_S_END, NULL, 0}};'%(n,sym))
    T.append('    {"%s", NULL, 0, s_%s, NULL, NULL, OAN_HOOK_POINTER, (oan_fn)%s, %s},'%(PLAIN[n],n,det,kind(n,'OAN_HOOK_POINTER',orig)))
imp('getaddrinfo','WS2_32.dll!getaddrinfo','d_getaddrinfo','(void *)&o_never')
imp('gethostbyname','WS2_32.dll!#52','d_gethostbyname','(void *)&o_gethostbyname')
imp('ws_connect','WS2_32.dll!#4','d_ws_connect','(void *)&o_ws_connect')
imp('ws_sendto','WS2_32.dll!#20','d_ws_sendto','(void *)&o_ws_sendto')
o+=S+['','const oan_target vrc_targets[] = {']+T+['};','#include "ntargets.h"','typedef char vrc_target_count[sizeof vrc_targets / sizeof vrc_targets[0] == VRC_NTARGETS ? 1 : -1];','']
open(sys.argv[1],'w').write('\n'.join(o))
