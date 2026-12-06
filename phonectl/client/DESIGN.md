# Giai đoạn 4: client C++ `phonectl-client.exe`

Client riêng thay cho `scrcpy.exe`. Nó **nói đúng giao thức scrcpy 5.0.1** với server fork (giữ nguyên các luồng video, audio, điều khiển), và thêm **một kênh phản hồi** để server điều khiển nghẽn theo độ trễ đầu-cuối thật. Relay (`phonectl-relay.exe`) giữ nguyên: client chỉ nói TCP thường tới `127.0.0.1:R`.

```
launcher ──adb──► push jar + file phiên, chạy server (adb shell app_process), giữ process sống
   │
   ├─► phonectl-relay.exe  (127.0.0.1:R ⇄ TLS LAN ⇄ server :P)   — không đổi
   └─► phonectl-client.exe --port R ...  (video + audio + control + phản hồi)
```

Lựa chọn client trong `config.json`: `"client": "scrcpy"` (mặc định, như hiện nay) hoặc `"phonectl"`. Hai client dùng chung server fork và relay, nên so sánh A/B được.

## Phân chia trách nhiệm

| Thành phần | Việc |
| --- | --- |
| Launcher (`client=phonectl`) | Tạo phiên LAN như hiện nay (relay, file phiên). Tự khởi động server: `adb shell CLASSPATH=... app_process / com.genymobile.scrcpy.Server 5.0.1 <tham số>`, với `scid` ngẫu nhiên, `tunnel_forward=true`, và các tham số lấy từ `scrcpyArgs` hỗ trợ được (`--video-codec`, `--video-bit-rate`, `--max-size`, `--max-fps`, `--audio-bit-rate`, `-w`/`--stay-awake`, `-S`/`--turn-screen-off`, `--no-audio`). Chạy `phonectl-client.exe`. Client thoát mã 0 thì dừng hẳn. Mã khác, hoặc server/relay chết, thì dọn dẹp và kết nối lại như hiện nay. |
| Client | Kết nối lần lượt video → audio → control tới `127.0.0.1:R`, đúng thứ tự như client gốc (relay gán vai trò theo thứ tự). Đọc dummy byte trên kết nối đầu, rồi metadata thiết bị, codec, gói tin. Giải mã, hiển thị, phát âm thanh, gửi thao tác, gửi phản hồi. |
| Server fork | Như giai đoạn 3, thêm: đọc phản hồi trên **chiều ngược của socket video** (client gốc không bao giờ ghi vào đó), và dùng độ trễ đầu-cuối làm tín hiệu nghẽn khi có phản hồi. |

Tham số dòng lệnh của client: `--port R`, `--title <tên>`, `--no-audio`, `--no-control`, `--turn-screen-off`, `--log <file>`. Không có bí mật nào trên dòng lệnh.

## Giao thức scrcpy 5.0.1

Định dạng chính xác (device meta, codec meta, header gói 12 byte, session meta khi xoay hoặc đổi cỡ, các control message) **lấy từ mã nguồn trong repo**: `server/src/main/java/com/genymobile/scrcpy/device/Streamer.java`, `DesktopConnection.java`, `control/ControlMessage*.java`, và client gốc tag v5.0.1 (`app/src/demuxer.c`, `app/src/control_msg.c`) để đối chiếu. Mọi chỗ parse phải có test bằng dữ liệu mẫu.

## Kênh phản hồi (client → server, trên socket video)

Socket video vốn chỉ chảy server → client. Client ghi ngược lên đó các bản ghi 16 byte, big-endian:

| Byte | Trường |
| --- | --- |
| 0 | `type` = 1 (ACK) |
| 1–3 | dự phòng, bằng 0 |
| 4–11 | `received`: tổng số byte **payload luồng video** client đã nhận (đếm từ byte đầu tiên sau dummy byte, gồm cả header và meta) |
| 12–15 | `audio_buffer_ms`: lượng âm thanh đang đệm phía client (chỉ để ghi log ở server) |

- Client gửi ACK sau mỗi gói video nhận đủ, gộp lại tối đa 1 ACK mỗi 10 ms.
- Server ghi lại `(offset cuối gói, thời điểm ghi xong)` cho mỗi gói đã ghi. Khi nhận ACK với `received ≥ offset`, độ trễ giao nhận của gói đó là `now - thời điểm ghi`. Con số này gồm hàng đợi kernel, driver Wi-Fi, hotspot và relay, tức mọi thứ phía điện thoại không đo được.
- Dữ liệu đang bay = `byte đã ghi - received`. Server chỉ ghi gói tiếp theo khi dữ liệu đang bay ≤ ngân sách (bitrate × `vlat`). Trong lúc chờ, khung tiếp tục già đi trong hàng đợi chính sách.
- Ngưỡng nghẽn theo độ trễ giao nhận (trung vị trượt của vài ACK gần nhất): > `vlat` thì nghẽn nhẹ, > 3 × `vlat` thì nghẽn nặng. Hai mức này giống hệt giai đoạn 3.
- Không có ACK nào trong 2 s đầu phiên (client gốc) thì server giữ nguyên hành vi giai đoạn 3. ACK ngừng giữa phiên thì quay về hành vi giai đoạn 3 sau 2 s.
- Server đọc ACK ở thread riêng. Dữ liệu sai định dạng thì bỏ qua kênh phản hồi, không làm hỏng phiên.

## Client: các khối

- **Mạng và giao thức**: 3 socket (Winsock), mỗi luồng một thread đọc. Parser tách khỏi I/O để test được bằng dữ liệu mẫu.
- **Video**: FFmpeg `libavcodec` (H.264/H.265, ưu tiên D3D11VA, không có thì giải mã phần mềm). Hiển thị luôn **khung mới nhất**: khung giải mã xong mà khung trước chưa được vẽ thì thay thế, không xếp hàng. SDL2 renderer (Direct3D 11). Bản đầu dùng `av_hwframe_transfer_data` sang NV12 rồi `SDL_UpdateNVTexture`, chưa cần zero-copy.
- **Xoay và đổi cỡ**: khi kích thước khung đổi thì tạo lại texture, giữ tỉ lệ, đổi cỡ cửa sổ cho vừa. Cửa sổ có thể đổi cỡ tự do, hình giữ tỉ lệ (letterbox).
- **Audio**: Opus qua FFmpeg, phát bằng SDL2 audio (48 kHz stereo). **Bộ đệm co giãn**: đo độ dao động thời điểm gói đến (jitter, cửa sổ trượt khoảng 5 s), mục tiêu = clamp(2 × p95 jitter + 20 ms, 40 ms, 300 ms). Lệch khỏi mục tiêu thì bù dần bằng `swr_set_compensation`, không nhảy cóc, không cắt tiếng. Hụt dữ liệu thì chèn im lặng rồi tăng mục tiêu. Không bao giờ bỏ gói âm thanh.
- **Điều khiển**: chuột trái thành chạm (`INJECT_TOUCH_EVENT`, toạ độ quy đổi về khung hình thiết bị), lăn chuột thành `INJECT_SCROLL_EVENT`, chuột phải thành Back, chuột giữa thành Home, bàn phím thành `INJECT_KEYCODE` (bảng SDL → Android) cộng `INJECT_TEXT` cho ký tự. Có `--turn-screen-off` thì gửi `SET_DISPLAY_POWER(off)` sau khi kết nối.
- **Thoát**: đóng cửa sổ thì thoát mã 0. Mất kết nối hoặc lỗi giao thức thì thoát mã khác 0, có dòng log nêu lý do.

## Build và test

- `client/CMakeLists.txt`, C++20, MSYS2 ucrt64 (g++, CMake, Ninja, pkg-config: `libavcodec`, `libavutil`, `libswresample`, `sdl2`). `client/build.ps1` build ra `client/build/phonectl-client.exe` và chép các DLL cần thiết cạnh exe (chạy được ngoài shell MSYS2).
- `client/tests`: test parser giao thức, bộ mã hoá control message (so từng byte với bản gốc), bản ghi ACK, logic bộ đệm âm thanh. Chạy bằng `client/tests/run-tests.ps1`, không cần điện thoại.
