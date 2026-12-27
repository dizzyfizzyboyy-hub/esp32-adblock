# ESP32 DNS Adblocker

ESP32 jadi WiFi Access Point + DNS server. Device yang connect ke AP ini lalu set DNS ke `192.168.4.1`: domain di blocklist dapat IP `0.0.0.0`, sisanya di-forward ke resolver atas.

## Bahan
- ESP32 DevKit / board ESP32 dengan 4MB flash (ekstensi partition baca/flash sesuai `arduino-cli` default)
- USB untuk flashing
- Device lain yang mau diblokir (HP, laptop, TV)

## Flashing
1. Arduino IDE: board `ESP32 Dev Module`. Firmware pakai core Arduino-ESP32 2.0.x atau 3.x.
2. Edit dulu blokir komentar di file: `AP_SSID` (default `AdblockAP`) dan `AP_PASS` (default placeholder `changeme123`, min 8 karakter). Jangan pakai password router asli.
3. Upload sketch ini. Kalau pakai CLI:
   ```
   arduino-cli core install esp32:esp32
   arduino-cli compile --fqdn esp32:esp32:esp32 .
   arduino-cli upload  --fqdn esp32:esp32:esp32 -p /dev/ttyUSB0 .
   ```
4. Connect ke WiFi `AdblockAP`. Serial 115200 menampilkan AP IP dan jumlah entri blocklist.
5. Di device, set DNS manual ke `192.168.4.1`.
6. Buka halaman mana pun; domain di blocklist gagal load, sisanya normal.

## Blocklist
Default 10 domain penanda (`doubleclick.net`, `googlesyndication.com`, dst). Untuk daftar lebih besar, upload `blocklist.txt` ke LittleFS, lalu buka halaman web di `http://192.168.4.1/` dan klik "Muat ulang blocklist" — ulang proses ini saat list berubah.

Format `blocklist.txt`:
```
# komentar
doubleclick.net
ads.example.com
```
Satu domain per baris, tanpa `http://` atau `/*`. Baris tanpa validitas skip. Maksimum 512 entri, 95 karakter per entri. Bila penuh, baris sisa diabaikan dan halaman web menandai `terpotong`; serial juga memwarning.

## Cara kerja
- Query nama dibaca dari header + question, hanya DNS query standar (QD=1, opcode 0). Yang lain dapat FORMERR.
- Nama dibandingkan case-insensitive, sama persis atau subdomain (pola `doubleclick.net` menangkap `ads.doubleclick.net`). Kata "doubleclick" di tengah domain lain tidak menangkap, karena boundary titik wajib ada.
- Domain terblokir: A record `0.0.0.0`, TTL 60, question tetap dipertahankan.
- Domain lain: dikirim ke upstream (default `8.8.8.8:53`). Respons balik ke client hanya kalau transaction ID cocok; kalau tidak ada respons dalam 1200ms, client dapat SERVFAIL.
- Satu query unggahan aktif sekaligus. Query berikutnya saat itu dapat SERVFAIL (stat `sibuk`), bukan ditunda.

## Batasan
- Tidak ada DNS-over-HTTPS/DNS-over-TLS. Browser atau app yang memakai DoH/DoT akan meloloskan blokir ini.
- Blokir berdasarkan nama domain, bukan IP. Domain tanpa blokir tetap bisa akses lewat IP langsung.
- DNS server ini tidak mencakup EDNS client subnet, DNSSEC validation, atau transfer zone.
- AP mode tanpa internet upstream untuk proses OTA/STA. Kalau perlu internet di ESP32-nya sendiri, switch ke STA + AP mode dengan `WiFi.softAP` tapi upstream harus reachable.
- Tidak ada rate limit per klien. Banyak query paralel bisa membuat slot forward penuh.

## Status
Gw belum pernah melakukan compile atau flashing di perangkat keras. Kode belum diuji. Yang paling mungkin perlu dicek di mesin kamu: tanda tangan fungsi `WiFiUDP`/`WebServer` antar versi core, dan kapasitas LittleFS untuk `blocklist.txt` (upload lewat plugin `arduino-littlefs-upload`).

## Lisensi
MIT