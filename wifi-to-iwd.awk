# The networks of a wpa_supplicant.conf as iwd files: DIR/<name>.psk, one per network.
# For install.sh:  awk -v dir=DIR -v dry=$dry -f wifi-to-iwd.awk wpa_supplicant.conf
# A file that is already there stays. With dry set it only says what it would write.
# The passphrase is never printed.

# iwd reads "\\" as one backslash and drops spaces at the start unless written "\s".
function iwd_text(v,    out, i, c) {
	out = ""
	for (i = 1; i <= length(v); i++) {
		c = substr(v, i, 1)
		out = out (c == "\\" ? "\\\\" : c)
	}
	return substr(out, 1, 1) == " " ? "\\s" substr(out, 2) : out
}
/^[ \t]*ssid="/ { s = $0; sub(/^[^"]*"/, "", s); sub(/"[^"]*$/, "", s) }
/^[ \t]*psk=/ { p = $0; sub(/^[ \t]*psk=/, "", p) }
/^[ \t]*}/ {
	f = dir "/" s ".psk"
	if (s ~ /^[A-Za-z0-9 _-]+$/ && p != "" && system("test -e \"" f "\"") != 0) {
		print (dry == "" ? "" : "would do: ") "Wi-Fi network \"" s "\" goes to iwd"
		if (p ~ /^"/) { gsub(/^"|"$/, "", p); p = "Passphrase=" iwd_text(p) } else p = "PreSharedKey=" p
		if (dry == "") { printf "[Security]\n%s\n", p >f; close(f) }
	}
	s = p = ""
}
