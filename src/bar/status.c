/* vola-bar, what the bar shows: network, volume, battery, the clock's timer.
 * Included by ../vola-bar.c, which has the types and the state. */

/* --- what the bar shows ---------------------------------------------------- */

static bool read_line(const char *path, char *buf, size_t size)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return false;
	bool ok = fgets(buf, (int)size, f) != NULL;
	fclose(f);
	if (ok)
		buf[strcspn(buf, "\n")] = 0;
	return ok;
}

static bool command_output(const char *cmd, char *buf, size_t size)
{
	FILE *f = popen(cmd, "r");
	if (!f)
		return false;
	size_t n = fread(buf, 1, size - 1, f);
	buf[n] = 0;
	return pclose(f) == 0;
}

/* One value out of "iwctl station IF show", by its label; empty when the label is absent.
 * "Connected network" is there only while connected. */
static void iwctl_field(char *out, size_t size, const char *text, const char *key)
{
	char clean[2048];
	size_t n = 0;
	for (const char *p = text; *p && n < sizeof clean - 1; p++) {
		if (*p == '\033') { /* colour codes: ESC [ ... letter */
			while (*p && !(*p >= '@' && *p <= '~' && *p != '['))
				p++;
			if (!*p)
				break;
			continue;
		}
		clean[n++] = *p;
	}
	clean[n] = 0;
	out[0] = 0;
	char *v = strstr(clean, key);
	if (!v)
		return;
	v += strlen(key);
	v += strspn(v, " \t");
	size_t len = strcspn(v, "\n");
	char *two = strstr(v, "  "); /* the columns are padded with spaces */
	if (two && (size_t)(two - v) < len)
		len = (size_t)(two - v);
	while (len && v[len - 1] == ' ')
		len--;
	if (len > size - 1)
		len = size - 1;
	memcpy(out, v, len);
	out[len] = 0;
}

/* Signal in dBm to four steps. */
static int rssi_level(int dbm)
{
	return dbm >= -55 ? 3 : dbm >= -67 ? 2 : dbm >= -78 ? 1 : 0;
}

/* True if a file matches the pattern; with value, only if one of them holds that line. */
static bool any_file(const char *pattern, const char *value)
{
	glob_t g;
	char buf[32];
	bool found = false;
	if (glob(pattern, 0, NULL, &g) == 0) {
		for (size_t i = 0; i < g.gl_pathc && !found; i++)
			found = !value || (read_line(g.gl_pathv[i], buf, sizeof buf) && !strcmp(buf, value));
		globfree(&g);
	}
	return found;
}

/* Wi-Fi name and signal, a cable, a Bluetooth device. The sysfs reads cost nothing; iwctl
 * is one short process, started on a kernel link event and once a minute while connected. */
static void update_network(void)
{
	char path[96], buf[4096], rssi[32];
	snprintf(path, sizeof path, "/sys/class/net/%s", cfg.wifi);
	wifi_present = cfg.wifi[0] && access(path, F_OK) == 0;
	ssid[0] = 0;
	if (wifi_present) {
		snprintf(path, sizeof path, "iwctl station %s show 2>/dev/null", cfg.wifi);
		if (command_output(path, buf, sizeof buf)) {
			iwctl_field(ssid, sizeof ssid, buf, "Connected network");
			iwctl_field(rssi, sizeof rssi, buf, "RSSI");
			wifi_level = rssi[0] ? rssi_level(atoi(rssi)) : 3;
		}
	}
	wired = any_file("/sys/class/net/e*/operstate", "up");
	/* shortcut: "connected" only. Whether the adapter is switched on is not shown: rfkill
	 * does not follow bluetoothctl's power switch, and asking BlueZ needs D-Bus. */
	bt_connected = any_file("/sys/class/bluetooth/hci*:*", NULL);
	dirty = true;
}

/* shortcut: the volume is read on the volume keys' signal and once a minute, so a change
 * made elsewhere (pavucontrol, an application) shows up to a minute late. Listen to
 * pipewire if that matters; it costs the pipewire client library in this process. */
static void update_volume(void)
{
	char buf[64];
	float v;
	if (command_output("wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null", buf, sizeof buf) &&
			sscanf(buf, "Volume: %f", &v) == 1) {
		volume = (int)(v * 100 + 0.5f);
		muted = strstr(buf, "MUTED") != NULL;
	} else {
		volume = -1;
	}
	dirty = vol_dirty = true;
}

static void update_battery(void)
{
	char path[128], buf[32];
	/* A name under /sys/class/power_supply, or a whole directory (tests use one). */
	const char *dir = cfg.battery[0] == '/' ? "" : "/sys/class/power_supply/";
	battery = -1;
	if (!cfg.battery[0])
		return;
	snprintf(path, sizeof path, "%s%s/capacity", dir, cfg.battery);
	if (!read_line(path, buf, sizeof buf))
		return;
	battery = atoi(buf);
	if (battery > 100)
		battery = 100;
	snprintf(path, sizeof path, "%s%s/status", dir, cfg.battery);
	charging = read_line(path, buf, sizeof buf) && strcmp(buf, "Charging") == 0;
}

/* Wake at the next full minute; every two seconds while the sound server is still starting.
 * Absolute wall-clock time, so the clock is right straight after a resume or a time change. */
static void arm_timer(void)
{
	struct timespec now;
	clock_gettime(CLOCK_REALTIME, &now);
	struct itimerspec it = {0};
	if (volume < 0 && volume_tries < 15) {
		volume_tries++;
		it.it_value.tv_sec = now.tv_sec + 2;
	} else {
		it.it_value.tv_sec = now.tv_sec - now.tv_sec % 60 + 60;
	}
	timerfd_settime(timer_fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &it, NULL);
}

static void tick(void)
{
	update_volume();
	update_battery();
	if (ssid[0])
		update_network(); /* the signal changes without a link event */
	else
		bt_connected = any_file("/sys/class/bluetooth/hci*:*", NULL);
	dirty = true;
	arm_timer();
}
