#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/input.h>

#define ACCDET_PATH "/dev/input/by-path/platform-mt635x-accdet-event"

static int get_jack_state(int fd, int *has_mic) {
    unsigned long sw = 0;
    if (ioctl(fd, EVIOCGSW(sizeof(sw)), &sw) < 0) {
        return -1;
    }
    int hp = !!(sw & (1UL << SW_HEADPHONE_INSERT));
    int mic = !!(sw & (1UL << SW_MICROPHONE_INSERT));
    int line = !!(sw & (1UL << SW_LINEOUT_INSERT));
    if (has_mic) *has_mic = mic;
    return (hp || mic || line);
}

static void apply_mic_route(int headset_mic) {
    if (headset_mic) {
        system("amixer -c 1 sset Audio_MicSource1_Setting ADC2 >/dev/null 2>&1; "
               "amixer -c 1 sset Audio_ADC_1_Switch On >/dev/null 2>&1; "
               "amixer -c 1 sset Audio_ADC_2_Switch On >/dev/null 2>&1; "
               "amixer -c 1 sset Audio_Preamp1_Switch IN_ADC2 >/dev/null 2>&1; "
               "amixer -c 1 sset Audio_Preamp2_Switch IN_ADC2 >/dev/null 2>&1");
    } else {
        system("amixer -c 1 sset Audio_MicSource1_Setting ADC1 >/dev/null 2>&1; "
               "amixer -c 1 sset Audio_ADC_1_Switch On >/dev/null 2>&1; "
               "amixer -c 1 sset Audio_ADC_2_Switch On >/dev/null 2>&1; "
               "amixer -c 1 sset Audio_Preamp1_Switch IN_ADC1 >/dev/null 2>&1; "
               "amixer -c 1 sset Audio_Preamp2_Switch IN_ADC1 >/dev/null 2>&1");
    }
}

int main(int argc, char **argv) {
    while (1) {
        int fd = open(ACCDET_PATH, O_RDONLY);
        if (fd < 0) {
            sleep(2);
            continue;
        }

        int current_mic = 0;
        int current_state = get_jack_state(fd, &current_mic);
        int last_state = current_state;
        int last_mic = current_mic;

        /* Apply initial route on daemon start */
        if (current_state == 1) {
            system("/usr/bin/sxmo_audio.sh route headphones");
        } else if (current_state == 0) {
            system("/usr/bin/sxmo_audio.sh route speaker");
        }
        if (current_state >= 0) {
            apply_mic_route(current_mic);
        }

        struct input_event ev;
        while (read(fd, &ev, sizeof(ev)) > 0) {
            if (ev.type == EV_SW) {
                if (ev.code == SW_HEADPHONE_INSERT ||
                    ev.code == SW_MICROPHONE_INSERT ||
                    ev.code == SW_LINEOUT_INSERT) {

                    /* Debounce delay (100ms) for jack contact settling */
                    usleep(100000);
                    current_state = get_jack_state(fd, &current_mic);
                    if (current_state >= 0 && current_state != last_state) {
                        last_state = current_state;
                        if (current_state == 1) {
                            system("/usr/bin/sxmo_audio.sh route headphones");
                        } else {
                            system("/usr/bin/sxmo_audio.sh route speaker");
                        }
                    }
                    if (current_state >= 0 && current_mic != last_mic) {
                        last_mic = current_mic;
                        apply_mic_route(current_mic);
                    }
                }
            }
        }

        close(fd);
        sleep(1);
    }
    return 0;
}
