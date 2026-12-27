# ESP32 DNS Adblocker

ESP32 sebagai DNS server via Access Point. Domain yang ada di blocklist dibalas dengan `0.0.0.0`, sisanya di-forward ke resolver default. Cara pakainya: semua device pakai WiFi `AdblockAP`, lalu atur DNS server-nya ke `192.168.4.1`.

## Bahan
- ESP32 (DevKit, 4MB flash)
- Baterai/USB untuk power
- Device lain yang mau di-block (HP, laptop)

## Cara pakai
1. Flash sketch ini lewat Arduino IDE. Board: `ESP32 Dev Module`.
2. Ubah `AP_SSID` dan `AP_PASS` (password min 8 karakter).
3. Upload, lalu connect ke WiFi `AdblockAP`.
4. Di device, set DNS manual ke `192.168.4.1`.
5. Buka halaman mana pun, yang blocklisted akan gagal load.

## Blocklist
Default ada 10 domain penanda (doubleclick, googlesyndication, dll). Untuk daftar lebih lengkap, upload `blocklist.txt` ke LittleFS lewat plugin "arduino-littlefs-upload" (Arduino IDE 2.x) atau `arduino-cli` + `arduino-littlefs-upload`, lalu upload ulang sketch.

Skrip nya nanya LittleFS dulu; kalau file ada dan berisi lebih dari 0 baris, file itu dipakai dan default diskip. Kalau tidak ada file, default dipakai.

```
# komentar
doubleclick.net
googleadservices.com
ads.example.com
```

Aturan: satu domain per baris, `#` untuk komentar, maksimal 256 entri dan 96 karakter per entri.

## Catatan
- DNS ini tidak mencakup DoH/DoT di client. Browser yang pakai DNS over HTTPS lewati blokir ini.
- IP dari blocklist balas `0.0.0.0`, bukan domain lain, jadi redirect tidak terjadi.
- `dns.start` tidak mendukung query rate limit, jadi beban panas ekstrem bisa bikin loop penuh.

## Build
Arduino IDE: pilih board ESP32, paste `dns_blocker.ino`, upload. Kalau mau lewat CLI:

```
arduino-cli compile --fqdn esp32:esp32:esp32 dns_blocker
arduino-cli upload  --fqdn esp32:esp32:esp32 -p /dev/ttyUSB0 dns_blocker
```

## Lisensi
MIT