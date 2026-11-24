# Agent Delegate

Thiết kế công cụ quản lý phiên worker để **agent khác gọi bằng CLI**, khởi đầu từ
`C:\Users\admin\.claude\delegate\dlg.py`. Đối tượng sử dụng đầu tiên là Claude Code;
giao thức không phụ thuộc riêng Claude.

**Trạng thái: thiết kế, chưa có runtime.** Các lệnh trong [DESIGN.md](DESIGN.md) là
hợp đồng đề xuất, chưa chạy được. Chưa thay thế hay sửa công cụ trong `.claude`.

## Mục tiêu

- Một phiên giữ ngữ cảnh qua nhiều lượt chạy bằng ID hội thoại của worker.
- Agent gửi việc, nhận ID ngay, theo dõi và đọc kết quả theo nhu cầu.
- JSON có phiên bản, lỗi có mã, đầu ra ngắn và gọi lại không tạo lượt trùng.
- Lưu trạng thái sau khi lệnh CLI kết thúc; quản lý timeout và cây tiến trình Windows.
- Agent gọi công cụ quyết định công việc; công cụ quản lý vòng đời và dữ liệu phiên.

## Điều hướng

- [DESIGN.md](DESIGN.md): mô hình dữ liệu, CLI/JSON, vòng đời, đồng thời, provider,
  phục hồi, cấu trúc triển khai và tiêu chí nghiệm thu.
- [Nguồn ban đầu](../README.md): workspace chứa dự án này và các dự án khác.

## Thiết lập, chạy và kiểm thử

Hiện chỉ có tài liệu; không cần cài dependency, khởi động dịch vụ hay cấu hình
credential. Chưa có mã nguồn hoặc bộ kiểm thử runtime để chạy.

Sau khi triển khai, agent gọi `dlg` từ workspace đang làm việc. Ví dụ,
`dlg start codex --task "Đọc README" --request-key review-01` mở phiên Codex
ở thư mục hiện tại và trả về `session_id` cùng `run_id`. Agent chờ lượt đó bằng
`dlg wait RUN` và gửi việc tiếp vào phiên bằng `dlg resume SESSION`.

Thiết lập dự kiến một lần trên Windows là cài project ở chế độ editable vào
virtual environment Python 3.11+ và thêm thư mục `Scripts` của môi trường đó vào
`PATH` của **tiến trình agent**. Khi ấy agent tìm được `dlg.exe` từ bất kỳ
workspace nào. Dữ liệu mặc định nằm ở `agent-delegate/.state/` trong checkout.

Khi triển khai, cập nhật mục này bằng lệnh chạy và kiểm thử đã kiểm chứng. Các ca
nghiệm thu bắt buộc nằm cuối [thiết kế](DESIGN.md#12-thứ-tự-triển-khai-và-nghiệm-thu).
