#!/bin/sh
# MediaTek MT6765 / MT6357 In-Call Audio Routing for Sxmo

. sxmo_common.sh

setup_audio() {
	# Unmute speech downlink, uplink, and mic
	amixer -c 1 cset name='Speech_DL_Mute' 0 >/dev/null 2>&1
	amixer -c 1 cset name='Speech_UL_Mute' 0 >/dev/null 2>&1
	amixer -c 1 cset name='Speech_Mic_Mute' 0 >/dev/null 2>&1

	# Ensure mic ADCs are active
	amixer -c 1 sset 'Audio_ADC_1_Switch' 'On' >/dev/null 2>&1
	amixer -c 1 sset 'Audio_ADC_2_Switch' 'On' >/dev/null 2>&1

	# Keep headphones if currently routed to headphones, otherwise switch to earpiece
	cur="$(sxmo_audio.sh route get 2>/dev/null || echo speaker)"
	if [ "$cur" = "headphones" ]; then
		sxmo_audio.sh route headphones >/dev/null 2>&1
	else
		sxmo_audio.sh route earpiece >/dev/null 2>&1
	fi
	return 0
}

reset_audio() {
	amixer -c 1 sset Voice_Amp_Switch Off >/dev/null 2>&1
	cur="$(sxmo_audio.sh route get 2>/dev/null || echo speaker)"
	if [ "$cur" != "headphones" ]; then
		sxmo_audio.sh route speaker >/dev/null 2>&1
	fi
	return 0
}

mute_mic() {
	amixer -c 1 cset name='Speech_Mic_Mute' 1 >/dev/null 2>&1
}

unmute_mic() {
	amixer -c 1 cset name='Speech_Mic_Mute' 0 >/dev/null 2>&1
}

"$@"
