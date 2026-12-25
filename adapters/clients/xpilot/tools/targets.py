# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# name, rva in 3.0.2, None or the rva of a call to it (for functions too small to be unique)
T=[
# the program's own helpers, called
('from_utf8',0x3d4990,None),('host_ip4',0x8854a0,None),('dealloc',0x898b0,None),
# the network manager's logic, called
('nm_connected',0x718f0,None),('nm_login',0x6ee40,None),('nm_error',0x71bb0,None),
('nm_pilot_pos',0x71c30,None),('nm_fast_pos',0x71350,None),('nm_atc_pos',0x6f790,None),
('nm_del_pilot',0x71200,None),('nm_del_atc',0x71190,None),('nm_text',0x74800,None),
('nm_radio',0x727c0,None),('nm_broadcast',0x6f870,None),('nm_metar',0x717a0,None),
('nm_pi_req',0x721d0,None),('nm_pi_resp',0x72670,None),('nm_query',0x6f9f0,None),
('nm_reply',0x70870,None),('nm_kill',0x71730,None),
('nm_meta',0x12d180,None),('tc_meta',0x12e930,None),('im_meta',0x12ce10,None),('xa_meta',0x12c290,None),
# hooked
('res_register',0x3c9260,None),
('fsd_connect',0x58200,None),('fsd_disconnect',0x58450,None),('fsd_send',0x5ad60,None),('nm_disconnect',0x78c20,None),
('nm_connect',0x77a20,None),('nm_tower',0x78130,None),('nm_ident',0x74140,None),('dns_lookup',0x87b000,None),('ui_table',0x4c80,'raw'),
('send_query',0x686e0,0x7a724),('send_reply',0x68850,0x76268),('send_leave',0x689c0,0x78cb4),('send_metar',0x68b30,0x75292),
('send_text',0x68ca0,0x7a911),('ser_fast',0x68e10,None),
('tok_pilot',0x5c1a0,0x6ef98),('tok_atc',0x5b940,0x6f209),('tok_pos',0x61c30,None),('tok_atcpos',0x5d230,None),
('tok_radio',0x64330,None),('tok_wallop',0x5db00,0x73eb3),('tok_pireq',0x62640,None),('tok_piresp',0x63090,None),
('sim_data',0x8a880,None),('sim_sub',0x8c530,None),('udp_read',0x885bc0,None),('udp_write',0x885e10,None),('sim_state',0x137f50,0x12c2d3),
('cfg_root',0x4fac0,None),('cfg_required',0x4fa30,None),
('net_servers',0x7e0d0,None),('net_version',0x4c600,None),('net_types',0x473c0,None),('net_ctaf',0x7a2f0,None),
('net_models',0x3ca70,None),('tc_validate',0x49650,None),('voice_up',0x2da00,None),('voice_note',0x1361c0,0x2ccb3),
]
