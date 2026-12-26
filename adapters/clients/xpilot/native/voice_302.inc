/* Written by tools/voicesig.py from the official xPilot 3.0.2 (Windows x64), sha256
   c8f0e07b09003011fbd6d76fc49351547874b901bff6300b275882a26dcd0596. Do not edit. */
static const oan_step A_object[] = {{OAN_S_STRING, "xpilot::AudioForVatsim", 0}, {OAN_S_ADD, NULL, -328}, {OAN_S_DREF, NULL, 0}, {OAN_S_ADD, NULL, 16}, {OAN_S_PTR, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_object[] = {{OAN_S_CODE, "40 55 48 8B EC 48 83 EC 50 48 8B 05", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_object[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_object "40 55 48 8B EC 48 83 EC 50 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 F8 4C"
static const oan_step A_connected[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 386}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_connected[] = {{OAN_S_ANCHOR, "voice", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_connected[] = {{OAN_S_ANCHOR, "voice begins", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_connected "48 89 5C 24 18 48 89 74 24 20 55 57 41 56 48 8D 6C 24 B9 48 81 EC A0 00"
static const oan_step A_disconnected[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 412}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_disconnected[] = {{OAN_S_CODE, "40 53 48 83 EC 20 45 33 C0 33 D2 48 8B D9 E8 ?? ?? ?? ?? 45 33 C0 BA 01", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_disconnected[] = {{OAN_S_ANCHOR, "voice ends", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_disconnected "40 53 48 83 EC 20 45 33 C0 33 D2 48 8B D9 E8 ?? ?? ?? ?? 45 33 C0 BA 01"
static const oan_step A_refresh[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 438}, {OAN_S_REL32, NULL, 0}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_refresh[] = {{OAN_S_CODE, "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 54 41 57 48 83 EC 30 69 91 B8 00 00 00 E8 03", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_refresh[] = {{OAN_S_ANCHOR, "radios told again", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_refresh "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 54 41 57 48 83 EC 30"
static const oan_step A_m_input[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 529}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_m_input[] = {{OAN_S_CODE, "48 89 5C 24 18 55 56 57 41 56 41 57 48 81 EC A0 00 00 00 48 8B 05 46 7C 81 02 48 33 C4 48 89 84", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_m_input[] = {{OAN_S_ANCHOR, "voice setting input", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_m_input "48 89 5C 24 18 55 56 57 41 56 41 57 48 81 EC A0 00 00 00 48 8B 05"
static const oan_step A_m_speaker[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 594}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_m_speaker[] = {{OAN_S_CODE, "48 89 5C 24 18 55 56 57 41 56 41 57 48 81 EC A0 00 00 00 48 8B 05 46 7A 81 02 48 33 C4 48 89 84", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_m_speaker[] = {{OAN_S_ANCHOR, "voice setting speaker", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_m_speaker "48 89 5C 24 18 55 56 57 41 56 41 57 48 81 EC A0 00 00 00 48 8B 05"
static const oan_step A_m_headset[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 659}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_m_headset[] = {{OAN_S_CODE, "48 89 5C 24 18 55 56 57 41 56 41 57 48 81 EC A0 00 00 00 48 8B 05 C6 7D 81 02 48 33 C4 48 89 84", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_m_headset[] = {{OAN_S_ANCHOR, "voice setting headset", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_m_headset "48 89 5C 24 18 55 56 57 41 56 41 57 48 81 EC A0 00 00 00 48 8B 05"
static const oan_step A_m_split[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 692}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_m_split[] = {{OAN_S_CODE, "48 89 5C 24 08 57 48 83 EC 20 48 8B F9 0F B6 DA 48 8B 49 38 E8", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_m_split[] = {{OAN_S_ANCHOR, "voice setting split", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_m_split "48 89 5C 24 08 57 48 83 EC 20 48 8B F9 0F B6 DA 48 8B 49 38 E8"
static const oan_step A_m_com1[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 726}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_m_com1[] = {{OAN_S_CODE, "40 53 48 83 EC 40 0F 57 C0 0F 29 74 24 30 F3 0F 10 35 ?? ?? ?? ?? F2 0F 5F C1 0F 29 7C 24 20 0F 28 D6 F2 0F 10 3D ?? ?? ?? ?? 48 8B D9 F2 0F 5D F8 0F 28 C7 F2 0F 5E 05 ?? ?? ?? ?? 66 0F 5A C8 0F 57 C0 F3 0F 59 C9 F3 0F 5C D1 0F 2E C2 77 09 0F 57 C0 F3 0F 51 C2 EB 08 0F 28 C2 E8 ?? ?? ?? ?? 48 8B 4B 38 F3 0F 5C F0 33 D2 0F 28 D6 E8 ?? ?? ?? ?? F2 0F 2C DF E8 ?? ?? ?? ?? 89 98 6C 01", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_m_com1[] = {{OAN_S_ANCHOR, "voice setting com1", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_m_com1 "40 53 48 83 EC 40 0F 57 C0 0F 29 74 24 30 F3 0F 10 35 ?? ?? ?? ?? F2 0F"
static const oan_step A_m_com2[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 760}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_m_com2[] = {{OAN_S_CODE, "40 53 48 83 EC 40 0F 57 C0 0F 29 74 24 30 F3 0F 10 35 ?? ?? ?? ?? F2 0F 5F C1 0F 29 7C 24 20 0F 28 D6 F2 0F 10 3D ?? ?? ?? ?? 48 8B D9 F2 0F 5D F8 0F 28 C7 F2 0F 5E 05 ?? ?? ?? ?? 66 0F 5A C8 0F 57 C0 F3 0F 59 C9 F3 0F 5C D1 0F 2E C2 77 09 0F 57 C0 F3 0F 51 C2 EB 08 0F 28 C2 E8 ?? ?? ?? ?? 48 8B 4B 38 F3 0F 5C F0 BA 01 00 00 00 0F 28 D6 E8 ?? ?? ?? ?? F2 0F 2C DF E8 ?? ?? ?? ?? 89", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_m_com2[] = {{OAN_S_ANCHOR, "voice setting com2", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_m_com2 "40 53 48 83 EC 40 0F 57 C0 0F 29 74 24 30 F3 0F 10 35 ?? ?? ?? ?? F2 0F"
static const oan_step A_m_effects[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 793}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_m_effects[] = {{OAN_S_CODE, "40 53 48 83 EC 20 48 8B 49 38 0F B6 DA 80 F2 01", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_m_effects[] = {{OAN_S_ANCHOR, "voice setting effects", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_m_effects "40 53 48 83 EC 20 48 8B 49 38 0F B6 DA 80 F2 01 E8 ?? ?? ?? ?? E8"
static const oan_step A_m_squelch[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 826}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_m_squelch[] = {{OAN_S_CODE, "40 53 48 83 EC 20 48 8B 49 38 0F B6 DA E8", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_m_squelch[] = {{OAN_S_ANCHOR, "voice setting squelch", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_m_squelch "40 53 48 83 EC 20 48 8B 49 38 0F B6 DA E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 88"
static const oan_step A_m_micvol[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 858}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_m_micvol[] = {{OAN_S_CODE, "48 8B 49 38 66 0F 6E CA 0F 5B C9 E9", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_m_micvol[] = {{OAN_S_ANCHOR, "voice setting micvol", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_m_micvol "48 8B 49 38 66 0F 6E CA 0F 5B C9 E9"
static const oan_step A_m_onheadset[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 898}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_m_onheadset[] = {{OAN_S_CODE, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F1 41 0F B6 F8 48 8B", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_m_onheadset[] = {{OAN_S_ANCHOR, "voice setting onheadset", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_m_onheadset "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F1 41 0F B6 F8 48 8B"
static const oan_step A_opened[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 924}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_opened[] = {{OAN_S_ANCHOR, "voice setting split", 0}, {OAN_S_ADD, NULL, 112}, {OAN_S_END, NULL, 0}};
static const oan_step P_opened[] = {{OAN_S_ANCHOR, "sound page opened", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_opened "48 81 C1 98 01 00 00 E9 ?? ?? ?? ?? CC CC CC CC"
static const oan_step A_closed[] = {{OAN_S_ANCHOR, "voice object", 0}, {OAN_S_ADD, NULL, 950}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_closed[] = {{OAN_S_ANCHOR, "voice setting split", 0}, {OAN_S_ADD, NULL, 96}, {OAN_S_END, NULL, 0}};
static const oan_step P_closed[] = {{OAN_S_ANCHOR, "sound page closed", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_closed "48 81 C1 98 01 00 00 E9 ?? ?? ?? ?? CC CC CC CC"
static const oan_step A_connect[] = {{OAN_S_ANCHOR, "voice begins", 0}, {OAN_S_ADD, NULL, 468}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_connect[] = {{OAN_S_CODE, "48 89 5C 24 08 57 48 83 EC 20 48 8B F9 48 81 C1 10 01 00 00 E8", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_connect[] = {{OAN_S_ANCHOR, "voice login", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_connect "48 89 5C 24 08 57 48 83 EC 20 48 8B F9 48 81 C1 10 01 00 00 E8"
static const oan_step A_account[] = {{OAN_S_ANCHOR, "voice begins", 0}, {OAN_S_ADD, NULL, 327}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_account[] = {{OAN_S_CODE, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8D 99 10 01 00 00 49 8B", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_account[] = {{OAN_S_ANCHOR, "voice account", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_account "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8D 99 10 01 00 00 49 8B"
static const oan_step A_start[] = {{OAN_S_ANCHOR, "voice setting split", 0}, {OAN_S_ADD, NULL, 42}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_start[] = {{OAN_S_CODE, "40 53 48 83 EC 20 48 83 B9 F0 10 00 00 00 48 8B", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_start[] = {{OAN_S_ANCHOR, "sound on", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_start "40 53 48 83 EC 20 48 83 B9 F0 10 00 00 00 48 8B D9 74 2E 48 83 B9 D0 10"
static const oan_step A_start_mic[] = {{OAN_S_ANCHOR, "voice setting input", 0}, {OAN_S_ADD, NULL, 281}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_start_mic[] = {{OAN_S_ANCHOR, "sound on", 0}, {OAN_S_ADD, NULL, 40}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_start_mic[] = {{OAN_S_ANCHOR, "microphone on", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_start_mic "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 70 48 8B 05"
static const oan_step A_start_headset[] = {{OAN_S_ANCHOR, "voice setting headset", 0}, {OAN_S_ADD, NULL, 281}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_start_headset[] = {{OAN_S_ANCHOR, "sound on", 0}, {OAN_S_ADD, NULL, 48}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_start_headset[] = {{OAN_S_ANCHOR, "headset on", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_start_headset "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 70 48 8B 05"
static const oan_step A_start_speaker[] = {{OAN_S_ANCHOR, "voice setting speaker", 0}, {OAN_S_ADD, NULL, 281}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_start_speaker[] = {{OAN_S_ANCHOR, "sound on", 0}, {OAN_S_ADD, NULL, 61}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_start_speaker[] = {{OAN_S_ANCHOR, "speaker on", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_start_speaker "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 70 48 8B 05"
static const oan_step A_mic[] = {{OAN_S_ANCHOR, "voice setting input", 0}, {OAN_S_ADD, NULL, 211}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_mic[] = {{OAN_S_CODE, "E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 83 B8 18 01 00 00 00 74 5C 49 8B 5F 38 E8 ?? ?? ?? ?? 48 8D 90", 0}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_mic[] = {{OAN_S_ANCHOR, "microphone chosen", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_mic "40 53 48 83 EC 30 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 28 48 8B DA"
static const oan_step A_headset[] = {{OAN_S_ANCHOR, "voice setting headset", 0}, {OAN_S_ADD, NULL, 211}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_headset[] = {{OAN_S_CODE, "E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 0F B6 98 6A 01 00 00 49 8B 4F 38 E8 ?? ?? ?? ?? 0F B6 D3 49 8B 4F", 0}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_headset[] = {{OAN_S_ANCHOR, "headset chosen", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_headset "40 53 48 83 EC 30 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 28 48 8B DA"
static const oan_step A_speaker[] = {{OAN_S_ANCHOR, "voice setting speaker", 0}, {OAN_S_ADD, NULL, 211}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_speaker[] = {{OAN_S_CODE, "E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 83 B8 30 01 00 00 00 74 5A 49 8B 5F 38 E8 ?? ?? ?? ?? 48 8D 90", 0}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_speaker[] = {{OAN_S_ANCHOR, "speaker chosen", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_speaker "40 53 48 83 EC 30 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 28 48 8B DA"
static const oan_step A_gain[] = {{OAN_S_ANCHOR, "voice setting com1", 0}, {OAN_S_ADD, NULL, 111}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_gain[] = {{OAN_S_ANCHOR, "voice setting com2", 0}, {OAN_S_ADD, NULL, 114}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_gain[] = {{OAN_S_ANCHOR, "radio volume", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_gain "48 8B 89 88 0F 00 00 E9 ?? ?? ?? ?? CC CC CC CC"
static const oan_step A_effects[] = {{OAN_S_ANCHOR, "voice setting effects", 0}, {OAN_S_ADD, NULL, 17}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_effects[] = {{OAN_S_CODE, "E8 ?? ?? ?? ?? 48 8B 5E 38 E8 ?? ?? ?? ?? 0F B6 90 79 01 00 00 48 8B CB E8 ?? ?? ?? ?? 48 8B CE", 0}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_effects[] = {{OAN_S_ANCHOR, "radio effects", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_effects "48 8B 89 88 0F 00 00 E9 ?? ?? ?? ?? CC CC CC CC"
static const oan_step A_squelch[] = {{OAN_S_ANCHOR, "voice setting squelch", 0}, {OAN_S_ADD, NULL, 14}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_squelch[] = {{OAN_S_CODE, "E8 ?? ?? ?? ?? 48 8B CE E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 66 0F 6E 88 74 01 00 00 0F 5B C9 48 8B 4E", 0}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_squelch[] = {{OAN_S_ANCHOR, "HF squelch", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_squelch "48 8B 89 88 0F 00 00 E9 ?? ?? ?? ?? CC CC CC CC"
static const oan_step A_micvol[] = {{OAN_S_ANCHOR, "voice setting micvol", 0}, {OAN_S_ADD, NULL, 12}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_micvol[] = {{OAN_S_CODE, "E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 66 0F 6E 80 6C 01 00 00 F3 0F E6 C0 45 0F 57 C0 0F 57 C9 F2 0F 5F", 0}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_micvol[] = {{OAN_S_ANCHOR, "microphone volume", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_micvol "40 53 48 83 EC 20 F3 0F 10 15 ?? ?? ?? ?? 48 8B D9 F3 0F 10 05"
static const oan_step A_onheadset[] = {{OAN_S_ANCHOR, "voice setting onheadset", 0}, {OAN_S_ADD, NULL, 29}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_onheadset[] = {{OAN_S_CODE, "E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 88 98 68 01 00 00 0F B6 D3 49 8B 4F 10 E8 ?? ?? ?? ?? E8", 0}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_onheadset[] = {{OAN_S_ANCHOR, "headset or speaker", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_onheadset "48 8B 89 88 0F 00 00 E9 ?? ?? ?? ?? CC CC CC CC"
static const oan_step A_tune[] = {{OAN_S_ANCHOR, "radios told again", 0}, {OAN_S_ADD, NULL, 194}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_tune[] = {{OAN_S_CODE, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B D9 8B F2 48 8B 89 E8 0F 00 00 41 8B F8 48 8B", 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_tune[] = {{OAN_S_ANCHOR, "radio tuned", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_tune "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B D9 8B F2 48 8B 89 E8"
static const oan_step A_transmit[] = {{OAN_S_CODE, "E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 80 B8 C9 01 00 00 00 74 2E 48 8B 4B 10 0F 57 C9 8B 81 C0 00 00 00", 0}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_transmit[] = {{OAN_S_CODE, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 30 8B F2 48 8B F9 48 8D 99 88", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_BACK, "48 8B 89 88 0F 00 00 E9", 8}, {OAN_S_END, NULL, 0}};
static const oan_step P_transmit[] = {{OAN_S_ANCHOR, "radio that transmits", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_transmit "48 8B 89 88 0F 00 00 E9 ?? ?? ?? ?? CC CC CC CC"
static const oan_step A_key[] = {{OAN_S_STRING, "Opened PTT", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_FUNC, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_key[] = {{OAN_S_CODE, "E9 ?? ?? ?? ?? 4D 85 C0 74 0D BA 18 00 00 00 49 8B C8 E9 ?? ?? ?? ?? C3 CC CC CC CC CC CC CC CC CC CC 4C 8B C2 85 C9 74 14 83 F9 01 75 21 48 8B 4A 10 33 D2 48 8B 49 38 E9 ?? ?? ?? ?? 4D 85 C0", 0}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step P_key[] = {{OAN_S_ANCHOR, "voice key", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_key "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 84 D2 74 7F C6 81 21 10 00 00 01"
static const oan_step A_level[] = {{OAN_S_STRING, "xpilot/audio/vu", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_FUNC, NULL, 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_BACK, "E8 ?? ?? ?? ?? 48 8B 4B 10 0F 57 F6", 64}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_level[] = {{OAN_S_CODE, "4C 8B 89 C8 02 00 00 41 B8 01 00 00 00 48 8B 91", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_ADD, NULL, -12}, {OAN_S_END, NULL, 0}};
static const oan_step P_level[] = {{OAN_S_ANCHOR, "microphone level", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_level "48 8B 89 88 0F 00 00 48 85 C9 0F 85"
static const oan_step A_heard[] = {{OAN_S_STRING, "xpilot/audio/com1_rx", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_FUNC, NULL, 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_BACK, "E8 ?? ?? ?? ?? 44 0F B6 C0", 32}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step B_heard[] = {{OAN_S_CODE, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8D B9 88 01 00 00 8B F2", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_ADD, NULL, -12}, {OAN_S_END, NULL, 0}};
static const oan_step P_heard[] = {{OAN_S_ANCHOR, "radio heard", 0}, {OAN_S_END, NULL, 0}}; /* where the first way led */
#define E_heard "48 8B 89 88 0F 00 00 48 85 C9 0F 85"
#define VOICE_PLACES(X) \
    X(object, "voice object") \
    X(connected, "voice begins") \
    X(disconnected, "voice ends") \
    X(refresh, "radios told again") \
    X(m_input, "voice setting input") \
    X(m_speaker, "voice setting speaker") \
    X(m_headset, "voice setting headset") \
    X(m_split, "voice setting split") \
    X(m_com1, "voice setting com1") \
    X(m_com2, "voice setting com2") \
    X(m_effects, "voice setting effects") \
    X(m_squelch, "voice setting squelch") \
    X(m_micvol, "voice setting micvol") \
    X(m_onheadset, "voice setting onheadset") \
    X(opened, "sound page opened") \
    X(closed, "sound page closed") \
    X(connect, "voice login") \
    X(account, "voice account") \
    X(start, "sound on") \
    X(start_mic, "microphone on") \
    X(start_headset, "headset on") \
    X(start_speaker, "speaker on") \
    X(mic, "microphone chosen") \
    X(headset, "headset chosen") \
    X(speaker, "speaker chosen") \
    X(gain, "radio volume") \
    X(effects, "radio effects") \
    X(squelch, "HF squelch") \
    X(micvol, "microphone volume") \
    X(onheadset, "headset or speaker") \
    X(tune, "radio tuned") \
    X(transmit, "radio that transmits") \
    X(key, "voice key") \
    X(level, "microphone level") \
    X(heard, "radio heard")
#define VOICE_NAMES(X) \
    X(6, "OnNetworkConnected") \
    X(7, "OnNetworkDisconnected") \
    X(8, "OnTransceiverTimer") \
    X(10, "setInputDevice") \
    X(11, "setSpeakerDevice") \
    X(12, "setHeadsetDevice") \
    X(13, "setSplitAudioChannels") \
    X(14, "setCom1Volume") \
    X(15, "setCom2Volume") \
    X(16, "disableAudioEffects") \
    X(17, "enableHfSquelch") \
    X(18, "setMicrophoneVolume") \
    X(19, "setOnHeadset") \
    X(20, "settingsWindowOpened") \
    X(21, "settingsWindowClosed")
static const oan_step A_names[] = {{OAN_S_STRING, "xpilot::AudioForVatsim", 0}, {OAN_S_ADD, NULL, -328}, {OAN_S_DREF, NULL, 0}, {OAN_S_END, NULL, 0}};
#define E_names "10 01 ?? ?? ?? ?? ?? ??"
