# phonectl-client

Client Windows C++20 thay `scrcpy.exe`, dùng giao thức **scrcpy 5.0.1** và ACK của
server fork. Client chỉ kết nối TCP tới relay tại `127.0.0.1`; launcher chịu trách
nhiệm chạy server, relay và ghép phiên. Xem [DESIGN.md](DESIGN.md) để biết hợp đồng.

## Build và chạy

Cần MSYS2 **ucrt64** tại `C:\msys64\ucrt64`, g++, CMake, Ninja, pkg-config,
FFmpeg (`libavcodec`, `libavutil`, `libswresample`) và SDL2. Không cần mạng lúc build,
script không cài thêm dependency. Trong thư mục `client`:

```powershell
.\build.ps1
.\build\phonectl-client.exe --help
.\build\phonectl-client.exe --port 27183 --title "Điện thoại" --turn-screen-off --log .\build\client.log
.\tests\run-tests.ps1
```

Thay port bằng cổng loopback của relay. `--no-audio`, `--no-control` phải khớp với
các socket được bật ở server/relay; `--turn-screen-off` cần control.
`build.ps1 -Toolchain <thư mục>` hỗ trợ ucrt64 ở vị trí khác. DLL được dò đệ quy
bằng `objdump -p` và chép cạnh exe; giữ toàn bộ thư mục `build` khi chạy ngoài MSYS2.
Trong sandbox Codex hạn chế named pipe, script tự dùng chế độ `-Sequential`:
CMake vẫn sinh đồ thị Ninja, PowerShell thực thi các lệnh theo thứ tự phụ thuộc.
Có thể chọn chế độ này thủ công; ngoài sandbox script dùng Ninja song song bình thường.

Video H.264/H.265 ưu tiên D3D11VA, lỗi thì chuyển sang CPU. SDL2 ưu tiên renderer
Direct3D 11, giữ tỉ lệ với viền đen; texture và cửa sổ đổi theo kích thước khung.
Chỉ giữ khung mới nhất, không tích hàng đợi video. Bản MVP hỗ trợ NV12/YUV420P
8 bit. Biến môi trường `PHONECTL_VIDEO_DECODER=software` ép giải mã CPU để chẩn đoán;
`SDL_RENDER_DRIVER=software` ép renderer phần mềm.

Opus giải mã thành stereo 48 kHz. Jitter đo bằng chênh lệch khoảng đến so với PTS
trong 5 giây, mục tiêu `clamp(2 × p95 + 20, 40, 300)` ms; thiếu tiếng thì chèn im
lặng, tăng mục tiêu rồi giảm dần. Resampler bù tốc độ tối đa 2%, không bỏ gói hay
cắt mẫu đang đệm. Log ghi buffer và mục tiêu. Bộ đệm có thể tăng nếu nguồn gửi
nhanh hơn thời gian thực kéo dài.

Chuột trái chạm/kéo, chuột phải Back, chuột giữa Home, bánh xe cuộn. Bàn phím dùng
chế độ text của scrcpy: phím điều hướng và Ctrl+chữ gửi Android keycode, ký tự gửi
UTF-8 INJECT_TEXT để tránh nhập hai lần. Khả năng nhập Unicode phụ thuộc Android
SDK injection/IME của thiết bị. Thông báo clipboard phía server được đọc để không
tắc socket; MVP chưa đồng bộ clipboard vào Windows.

ACK 16 byte big-endian được gửi trên chiều ngược socket video, tối đa mỗi 10 ms,
gồm mọi byte hoàn tất sau dummy: device meta, codec, session, header và payload.
ACK đang chờ vẫn được gửi khi không có gói mới. Đóng cửa sổ trả **0**; mất kết nối,
giao thức hoặc decoder lỗi trả **1**, kèm lý do trên stderr và file `--log` nếu có.

## Mã nguồn và kiểm thử

- `src/protocol.*`, `src/input.*`: parser thuần, encoder điều khiển, ánh xạ phím/toạ độ.
- `src/net.*`: Winsock và đọc/ghi đủ byte; `src/client.*`: phiên, các thread, ACK và SDL UI.
- `src/media.*`, `src/jitter.*`: FFmpeg, slot khung mới nhất, audio callback và bộ đệm thích nghi.
- `tests/unit.cpp`: fixture metadata/session/packet, control byte-exact theo
  `app/tests/test_control_msg_serialize.c` của scrcpy 5.0.1, ACK, jitter và input.
- `tests/smoke.cpp`: server loopback giả, sinh H.264/H.265 bằng libx264/libx265 của
  FFmpeg, Opus silence, TCP chia nhỏ, ACK offset/audio, resize, control, đóng cửa sổ,
  lỗi giao thức và disconnect. H.264 ép CPU, H.265 thử D3D11VA rồi fallback nếu cần;
  kiểm tra slot khung mới nhất. Audio dùng SDL dummy; cửa sổ test hiện ngắn rồi tự đóng.

`tests/run-tests.ps1 -SkipBuild` dùng bản build có sẵn. Kiểm thử chạy với PATH chỉ
gồm Windows để xác minh DLL đóng gói. Test không cần ADB hay điện thoại; không thay
thế kiểm tra D3D11VA, âm thanh thật và thao tác trên thiết bị thật.
