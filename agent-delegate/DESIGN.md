# Thiết kế Agent Delegate

Ngày: 2026-11-24. Trạng thái: đề xuất để triển khai, chưa có runtime.

## 1. Bài toán và phạm vi

Agent điều phối cần giao một việc, tiếp tục làm việc khác, rồi lấy kết quả hoặc
gửi lượt tiếp theo vào đúng hội thoại. Sau khi lệnh gọi bị timeout hoặc agent mất
context, nó phải tìm lại được phiên bằng ID hoặc request key.

`dlg.py` hiện tại gọi `codex|agy` đồng bộ, lưu brief/log/report cho mỗi lần chạy và
cắt ngắn báo cáo in ra. Nó chưa lưu quan hệ giữa các lượt và ID hội thoại native,
chưa có giao thức truy vấn trạng thái hay dừng tiến trình. Ngoài ra, `--model` chưa
được truyền cho nhánh Codex, tên run chỉ chính xác đến giây và mã lỗi worker chưa
được trả qua exit code của wrapper.

Phiên bản đầu tập trung CLI, chạy cục bộ trên Windows, dữ liệu cùng máy và cùng
user. Agent gọi tự quyết định phân công; manager không tự lập kế hoạch, sinh thêm
worker, commit, push, chọn worktree hoặc retry công việc. Giao diện MCP có thể dùng
lại application service sau này; không cần server luôn bật cho phiên bản đầu.

## 2. Ba thực thể riêng biệt

| Thực thể | Ý nghĩa | Thời gian sống |
| --- | --- | --- |
| Session `s_...` | Một hội thoại với một worker trong một workspace cố định | Qua nhiều lượt, tồn tại sau khi CLI thoát |
| Run `r_...` | Một brief gửi vào session, cùng kết quả của lượt đó | Từ nhận yêu cầu đến trạng thái kết thúc |
| Process | Supervisor và cây tiến trình worker thực thi run | Chỉ trong lúc thực thi |

Session có `provider_session_id` riêng, ví dụ ID hội thoại của Codex. ID manager
không thay cho ID native và không phụ thuộc PID. Đóng tiến trình sau một lượt
không đồng nghĩa xóa hội thoại. Đổi worker hoặc workspace phải tạo session mới.

Mỗi session chỉ có một run chưa kết thúc. Gửi thêm việc lúc đang chạy trả lỗi
`session_busy`; không âm thầm tạo hội thoại mới hoặc nhét nội dung vào stdin đang mở.
Phiên bản đầu chỉ tiếp tục giữa các lượt, chưa hỗ trợ steering giữa lượt.

## 3. Hợp đồng dành cho agent

- Mặc định stdout đúng **một JSON object**, UTF-8, không ANSI/progress/banner.
  `--help` là ngoại lệ trả văn bản hướng dẫn. stderr chỉ dành cho chẩn đoán wrapper.
- Envelope luôn có `v`, `ok`, `data`, `error`. Schema v1 ổn định; bổ sung trường
  tương thích, thay nghĩa hoặc xóa trường phải tăng major version.
- `start` và `resume` chạy nền, trả sau khi ghi nhận yêu cầu bền vững và thử khởi
  động supervisor; phản hồi không chờ worker hoàn tất. `pending` là trạng thái hợp lệ.
- `--request-key` bắt buộc với `start`/`resume`. Cùng key và cùng payload trả đúng
  session/run trước đó. Cùng key với payload khác trả `request_key_conflict`.
- `status` mặc định chỉ trả metadata; `wait` trả thay đổi đáng chú ý; `read` mới
  lấy nội dung. Không tự đổ toàn bộ log vào context của agent.
- `wait` mặc định 20 giây, tối đa 55 giây. Hết thời gian chờ chỉ trả snapshot;
  không hủy worker. Timeout thực thi là tham số độc lập `--run-timeout`.
- ID dùng UUID với prefix, timestamp UTC theo RFC 3339. Không dùng tên dễ đổi hoặc
  `--last` để chọn session. Đường dẫn trả ra là đường dẫn tuyệt đối.
- Không tự nâng quyền hay bật bỏ qua sandbox. Lỗi cần tương tác chỉ được phân loại
  khi provider đưa bằng chứng có cấu trúc; nếu không, giữ lỗi worker gốc.

`ok=true` nghĩa là **lệnh quản lý đã được xử lý**, không phải nhiệm vụ đã thành
công. Kết quả thực thi nằm trong `run.state`, `worker_exit_code` và `task_report`.
Một run `succeeded` chỉ xác nhận worker kết thúc thành công theo giao thức; agent
gọi vẫn phải đánh giá báo cáo và bằng chứng kiểm thử.

## 4. CLI đề xuất

Agent gọi `dlg <thao-tác>`. Bản Windows cung cấp `dlg.exe` qua console entry point
`dlg = "delegate.cli:main"` của Python. Agent có thể gọi executable bằng mảng đối số,
đọc JSON từ stdout và lấy exit code trực tiếp. `dlg start` lấy thư mục hiện tại
làm workspace mặc định. Dùng `--dir DIR` nếu agent đang đứng ở thư mục khác.

| Lệnh | Công dụng |
| --- | --- |
| `dlg start WORKER --brief FILE --request-key KEY [--dir DIR]` | Tạo session và run đầu tiên trong một transaction |
| `dlg resume SESSION --brief FILE --request-key KEY` | Gửi lượt mới vào hội thoại đã lưu |
| `dlg status ID` | Đọc trạng thái của session hoặc run |
| `dlg list [--dir DIR] [--limit N] [--cursor CURSOR]` | Tìm lại session theo trang |
| `dlg lookup --request-key KEY` | Tìm session/run khi agent mất phản hồi từ lệnh ghi |
| `dlg wait RUN [RUN ...] [--timeout N] [--after CURSOR]` | Chờ thay đổi của tối đa 8 run |
| `dlg read RUN [--section SECTION] [--max-bytes N] [--cursor CURSOR]` | Đọc kết quả theo trang, mặc định là summary |
| `dlg cancel RUN` | Yêu cầu dừng lượt đang chạy |
| `dlg recover RUN` | Đối soát run mất supervisor |
| `dlg doctor WORKER` | Báo khả năng provider và môi trường |

`start`/`resume` nhận đúng một nguồn brief: `--brief FILE`, `--task TEXT` hoặc
`--stdin`. Khuyến nghị file/stdin để tránh giới hạn độ dài và escaping shell.
Đường dẫn `--brief` tính theo cwd của lệnh gọi; `--dir` là workspace của worker.
Manager đọc nội dung một lần và lưu snapshot trước khi nhận việc. File brief thay
đổi sau đó không ảnh hưởng run đã nhận.

`--access read-only|workspace-write` được chốt khi tạo session, mặc định read-only.
`--model`, `--effort`, `--fast`, `--run-timeout` là cấu hình lượt; lượt sau kế thừa
giá trị đã giải quyết của lượt trước nếu không ghi đè. Provider từ chối tùy chọn
không hỗ trợ thay vì bỏ qua. Mọi cấu hình thực tế được lưu trong run.
`--run-timeout` mặc định 1700 giây như script gốc, tính từ khi supervisor bắt đầu
thực thi run, bao gồm thời gian launch worker.

`--state-dir DIR` là tùy chọn toàn cục. Với bản cài editable từ checkout, mặc định
là `.state/` ở gốc project Agent Delegate, xác định theo vị trí package. Vì vậy
agent có thể chạy `dlg wait` từ thư mục khác mà vẫn tìm đúng run.
Phiên bản đầu không import log/phiên cũ và không cài shim vào `.claude`.

### Ví dụ vòng sử dụng

Ví dụ PowerShell theo giao thức đề xuất. Agent đứng ở workspace cần đọc và lấy
cả hai ID từ phản hồi của lượt đầu.

```powershell
$reply = dlg start codex --task "Đọc README và tìm lệnh test" --request-key review-01 | ConvertFrom-Json
if (!$reply.ok) { throw $reply.error.code }
$run = $reply.data.run_id
$session = $reply.data.session_id
dlg wait $run
```

Nếu lượt vẫn chạy, agent gọi lại `dlg wait $run --after CURSOR` với cursor vừa nhận.
Khi lượt thành công, agent đọc báo cáo bằng `dlg read $run`. Nếu cần hỏi thêm,
agent gửi lượt mới vào cùng hội thoại bằng
`dlg resume $session --task "Giải thích cách chạy riêng bộ unit test" --request-key review-02`.

### Phản hồi khi nhận việc

```json
{"v":1,"ok":true,"data":{"session_id":"s_EXAMPLE","run_id":"r_EXAMPLE","state":"pending","accepted":true,"replayed":false},"error":null}
```

Phản hồi `wait` khi hoàn tất, không kèm raw log:

```json
{"v":1,"ok":true,"data":{"changes":[{"run_id":"r_EXAMPLE","state":"succeeded","worker_exit_code":0,"task_report":{"status":"done","source":"worker_report","verified_by_manager":false},"summary_available":true}],"cursor":"OPAQUE","timed_out":false},"error":null}
```

Lỗi xung đột có hành động tiếp theo cụ thể:

```json
{"v":1,"ok":false,"data":null,"error":{"code":"session_busy","message":"Session already has an active run.","retryable":true,"details":{"active_run_id":"r_EXAMPLE"},"suggested_action":"wait"}}
```

### Lỗi và giới hạn đầu ra

| Exit code CLI | Ý nghĩa |
| --- | --- |
| 0 | Xử lý lệnh thành công, kể cả truy vấn một run failed hoặc wait hết thời gian |
| 2 | Đối số/payload không hợp lệ |
| 3 | Không tìm thấy ID/request key |
| 4 | Xung đột session, workspace hoặc request key |
| 5 | Provider/khả năng không hỗ trợ hoặc môi trường thực thi chưa sẵn sàng |
| 1 | Lỗi nội bộ/IO, không được coi là đã nhận việc nếu chưa có durable record |

Worker exit code được lưu riêng; không dùng nó làm exit code của lệnh `status`.
Sau lỗi IO hoặc mất kết nối, agent dùng `lookup` hoặc gửi lại **cùng request key**
để biết việc đã được nhận hay chưa.

`read` mặc định 8 KiB, tối đa 32 KiB nội dung mỗi trang, tính theo UTF-8 trước JSON
escaping. Trả `next_cursor`, `has_more`, `complete`; cursor gắn với run/section và
thế hệ artifact, giữ ranh giới UTF-8. `complete=false` cho nội dung còn đang ghi.
`list` mặc định 20 session, tối đa 100. Cursor sai hoặc dùng nhầm stream trả lỗi,
không tự quay về đầu. Giới hạn là ngân sách byte có thể dự đoán, không ước lượng token.

Agent nên lưu session ID, run ID, request key và cursor. Quy trình: start → wait
→ read summary → đọc detail nếu cần → resume/cancel theo yêu cầu. Không poll liên
tục; không dùng phản hồi accepted để kết luận done. Report của worker là dữ liệu,
không được diễn giải thành lệnh quản lý hoặc tự cấp quyền.

## 5. Trạng thái và tính nhất quán

Session có `activity` suy ra: `idle`, `busy`, `uncertain`; kết quả nằm ở từng run.
Một lượt thất bại không biến cả hội thoại thành session đã kết thúc.

```mermaid
stateDiagram-v2
    [*] --> pending
    pending --> starting
    pending --> failed: supervisor không khởi động
    pending --> cancelled
    pending --> uncertain: mất dấu launch
    starting --> running
    starting --> failed
    running --> succeeded
    running --> failed
    starting --> cancelling: cancel / timeout
    running --> cancelling: cancel / timeout
    cancelling --> cancelled
    cancelling --> timed_out
    starting --> uncertain: mất ownership
    running --> uncertain: mất ownership
    cancelling --> uncertain: chưa xác nhận đã dừng
    uncertain --> running: xác minh supervisor vẫn sở hữu
    uncertain --> interrupted: xác minh tiến trình đã chết
```

Trạng thái kết thúc: `succeeded`, `failed`, `cancelled`, `timed_out`, `interrupted`.
Chỉ kết thúc sau khi tiến trình/cây tiến trình đã thoát và stream đã được thu dọn.
`uncertain` không kết thúc, vẫn giữ lock. Heartbeat cũ chỉ là dấu hiệu cần kiểm tra,
không chứng minh worker chết và không cho phép tự khởi động lại.

Mỗi run có `version`; tăng khi đổi state, xác nhận native session ID hoặc công bố
kết quả. Raw output/heartbeat không đánh thức `wait`. `wait` trả ngay nếu state
đã thay đổi từ cursor; lần đầu trả ngay nếu có run terminal/uncertain, còn lại chờ.
Hết hạn trả snapshot ngắn cùng cursor mới, không phát lại nội dung đã giao.

## 6. Lưu trữ và chạy đồng thời

SQLite là nguồn sự thật cho metadata, dùng transaction, foreign keys, WAL,
`synchronous=FULL` và busy timeout có giới hạn. File lớn nằm trong artifact store.

| Bảng | Trường chính |
| --- | --- |
| `sessions` | id, worker, workspace_canonical, access, provider_session_id, created_at, updated_at |
| `runs` | id, session_id, turn_number, state, version, effective_config, owner_token, supervisor_identity, worker_identity, heartbeat_at, started_at, ended_at, worker_exit_code, stop_reason, usage, error |
| `requests` | request_key UNIQUE, operation, canonical_payload_hash, session_id, run_id |
| `workspace_leases` | run_id, workspace_canonical, access; tạo/kiểm tra dưới write transaction |
| `events` | run_id, sequence, type, timestamp, compact_payload; UNIQUE(run_id, sequence) |

Constraint đảm bảo một run chưa kết thúc mỗi session và turn number không trùng.
Request hash gồm thao tác, session/workspace, worker, brief snapshot, preamble
snapshot và cấu hình đã giải quyết. Tra request key trước khi kiểm tra session busy.
Với key đã có, so sánh theo snapshot/defaults của lần nhận đầu tiên, không kế thừa
lại từ run mới nhất; retry một yêu cầu cũ phải tìm đúng run dù session đã đi tiếp.
ID dùng ngẫu nhiên, không dựa riêng thời gian.

Hai session read-only có thể cùng workspace. Run workspace-write cần độc quyền
so với mọi run dùng thư mục đó hoặc cây thư mục chồng lấn, kể cả reader. Chuẩn hóa
đường dẫn thực, xử lý junction/symlink và so sánh không phân biệt hoa thường trên
Windows; kiểm tra và ghi lease trong cùng transaction. Xung đột trả
`workspace_busy`, không tự xếp hàng. Giới hạn tổng run đồng thời cấu hình theo máy.
Lock chỉ điều phối run của manager dùng cùng store; không khóa editor/process bên
ngoài hoặc một instance dùng state directory khác.

Artifacts mỗi run:

```text
.state/
  state.sqlite3
  runs/r_<uuid>/
    brief.md            # brief thực gửi đi, gồm preamble đã snapshot
    request.json        # cấu hình đã giải quyết; không lưu environment/credential
    stdout.jsonl        # raw provider events; stdout.log nếu provider không dùng JSON
    stderr.log
    final.md            # final message nguyên vẹn trước khi tách summary/detail
    summary.txt
    detail.md           # tùy chọn, chỉ tạo khi có nội dung
```

Brief/artifact ban đầu ghi file tạm rồi atomic rename trước khi công bố run.
Nếu lỗi trước commit, không launch. Nếu commit xong nhưng phản hồi mất, lookup
phải tìm lại được. Artifact còn sót mà không có DB record không được tự thực thi.
Final report được ghi hoàn chỉnh trước transaction terminal. Nếu crash ở giữa,
recovery đối soát dữ liệu, không chạy lại công việc để tạo report.

## 7. Supervisor và phục hồi trên Windows

Mỗi run có một supervisor Python riêng, tách khỏi lệnh CLI gọi ban đầu, ẩn cửa sổ,
không kế thừa pipe stdout/stderr của agent gọi. Không cần daemon. Supervisor sở hữu
worker, thu stream liên tục xuống file, cập nhật heartbeat và xử lý stop request.
Không giữ toàn bộ output trong RAM và không dùng shell để ghép brief vào command.

Trước launch, supervisor nhận ownership bằng CAS có owner token. Process identity
gồm PID và thời điểm tạo tiến trình; PID riêng lẻ không đủ để xác nhận ownership.
Mọi cập nhật state kiểm tra owner token để supervisor cũ không ghi đè kết quả mới.

Trên Windows dùng Job Object cho cây worker, kill-on-close; worker phải được gắn
vào job trước khi được chạy. Hạn chế của nested jobs và Python/launcher đang cài
phải được kiểm chứng khi triển khai. Nếu không tạo được cơ chế quản lý cây tiến
trình, trả lỗi môi trường trước khi để worker chạy ngoài quản lý.

`cancel` chỉ ghi stop request của run, không kill PID tùy ý. Supervisor thử dừng
nhẹ nếu provider/platform hỗ trợ, chờ tối đa 5 giây rồi kết thúc job. Timeout dùng
cùng đường dừng, lưu nguyên nhân riêng. Giữ output đã thu, drain stream trước khi
chốt trạng thái. Nếu run đã terminal, cancel trả trạng thái hiện có. Tranh chấp
giữa hoàn tất và cancel phải được chốt bằng CAS cùng bằng chứng thoát tiến trình;
không ghi đè một trạng thái terminal đã commit.
Supervisor kiểm tra stop request trước launch để run đã bị hủy trong lúc pending
không khởi động worker sau đó.

`recover` kiểm tra identity, heartbeat, artifacts và trạng thái OS. Tiến trình đã
chết được đánh dấu interrupted và nhả lease; còn sống nhưng không xác minh được
ownership thì giữ uncertain. Không kill theo PID cũ, không tự resume/retry.
Một start đã ghi nhận nhưng chưa có launch receipt sau crash cũng phải đối soát;
không giả định spawn chưa xảy ra. Không hứa exactly-once cho tác động của worker.

## 8. Adapter cho từng worker

Application service phụ thuộc các interface `SessionStore`, `ArtifactStore`,
`WorkerProvider`, `ProcessController`, `Clock`, được truyền qua constructor.
Provider chỉ lo command, protocol, native session ID, events và capability;
không tự ghi DB hoặc quyết định scheduling.

| Khả năng | Codex | AGY |
| --- | --- | --- |
| Chạy không tương tác | Có tài liệu `exec` | Script gốc dùng `-p`; cần xác minh contract |
| Events có cấu trúc | Có tài liệu `--json` | Chưa xác minh |
| Resume đúng ID | Có tài liệu `exec resume SESSION_ID` | Chưa xác minh |
| Read-only được runtime enforce | Có sandbox CLI; cần kiểm thử trên máy | Chưa xác minh; prompt không đủ |

Codex adapter lấy native ID từ `thread.started`, lưu sớm khi event đến. Resume
luôn chỉ định ID đã lưu, tuyệt đối không dùng `--last`. Không sử dụng ephemeral
session. Khác ID dự kiến hoặc không có native ID phải được báo rõ; một run đã
chạy thành công vẫn có thể có `resumable=false` nếu không thu được ID.

Command/flag cụ thể phải kiểm thử theo version CLI đã cài, đặc biệt khi resume
và áp dụng sandbox. Capability do adapter/version probe đã kiểm chứng cung cấp;
không đoán bằng tên executable. `doctor` phân biệt installed, compatible, resumable
và enforced_access. Không quảng cáo một khả năng chỉ vì prompt đã yêu cầu nó.

Phiên bản đầu triển khai Codex đầy đủ trước. Chỉ bật adapter AGY sau khi kiểm chứng
launch không tương tác, cơ chế quyền và cách lấy kết quả; resume là capability
riêng. Thiếu native resume trả `unsupported_capability`; không âm thầm gửi lại
summary rồi gọi đó là tiếp tục cùng phiên.

## 9. Báo cáo, quyền và tương thích nguồn gốc

Giữ ý tưởng báo cáo ngắn và phần dài sau marker dòng riêng `---DETAIL---`. Lưu raw
final message nguyên vẹn; tách summary/detail vào artifacts, không làm mất nội
dung khi CLI giới hạn trang đọc. Preamble yêu cầu báo cáo STATUS, file thay đổi,
kiểm thử và việc còn thiếu. `task_report.status` chỉ có giá trị khi parse được,
nếu thiếu trả unknown; không suy diễn done từ exit code 0.

Giữ `--task/--brief`, `--model`, `--readonly` như alias cho access read-only,
`--fast`, `--effort` theo capability. Không giữ nguyên giao diện gọi worker đứng
đầu của script cũ trong bản đầu; agent sử dụng giao thức mới bằng entry point mới.
Không cần sửa công cụ cũ để thử hoặc xem xét thiết kế này.

Access/scope phải là input rõ ràng của agent gọi. Brief và báo cáo không thay đổi
các trường điều khiển manager. Scope bằng văn bản không thay thế sandbox runtime;
nếu provider không enforce được profile đã yêu cầu, từ chối launch.

Không tự thêm `--dangerously-skip-permissions`, đọc credential, import biến môi
trường vào DB hoặc nâng quyền. Truyền môi trường cần thiết cho CLI theo cấu hình
thực thi, không dump environment ra artifact. Lỗi xác thực/quyền trả mã rõ nếu
provider hỗ trợ; không treo chờ nhập tương tác trong pipeline agent.

## 10. Nguồn đã kiểm tra và giới hạn xác minh

- Đã đọc script và preamble gốc tại `.claude/delegate`; không đọc runs hoặc usage
  của các công việc cũ, không sửa nguồn gốc.
- Metadata package cài trên máy ghi `@openai/codex` version `0.166.0`. Chưa gọi
  Codex hoặc AGY để xác minh contract thực thi.
- [Non-interactive mode](https://developers.openai.com/codex/noninteractive/): JSONL,
  event `thread.started`, output cuối và resume theo session ID.
- [CLI reference](https://developers.openai.com/codex/cli/reference/): command và
  tùy chọn hiện hành. Tài liệu web có thể khác version cài trên máy.

## 11. Cấu trúc mã nguồn khi triển khai

```text
agent-delegate/
  README.md
  DESIGN.md
  pyproject.toml            # [project.scripts] đăng ký lệnh dlg
  delegate/
    cli.py                  # parse input, xuất JSON, exit code
    service.py              # start/resume/status/wait/read/cancel/recover
    models.py               # ID, state, errors, request/response
    store.py                # SQLite transactions, ownership, workspace leases
    artifacts.py            # snapshot, atomic publish, đọc theo cursor
    supervisor.py           # vòng đời một run, thu events, timeout
    processes.py            # Windows Job Object và process identity
    providers/
      base.py
      codex.py
      agy.py                # chỉ kích hoạt khi capability được kiểm chứng
  tests/
    fake_worker.py
    test_*.py
  .state/                   # runtime, Git ignore
```

Khi cài project ở chế độ editable, trình cài tạo launcher trong thư mục `Scripts`
của virtual environment. Cấu hình PATH cho agent trỏ đến thư mục đó. Hàm `main`
thiết lập UTF-8 cho luồng CLI và khởi tạo các thành phần của manager.

## 12. Thứ tự triển khai và nghiệm thu

1. Store, model, giao thức JSON và provider giả: start/status/list/lookup/read.
2. Supervisor chạy nền, wait/cancel/timeout và phục hồi; kiểm thử cây tiến trình
   trên Windows trước khi bật worker thật.
3. Codex native resume, lưu capability/version, preamble/report; sau đó mới AGY.

Các ca bắt buộc dùng worker giả, không tốn lượt gọi model:

- Gửi cùng key hai lần, cả tuần tự lẫn đồng thời, chỉ có một run và một launch;
  thay brief/config với cùng key trả conflict.
- Hai resume đồng thời trong một session chỉ một lệnh được nhận. Writer loại trừ
  reader/writer ở cùng đường dẫn hoặc parent/child; reader đồng thời được phép.
- CLI gọi kết thúc nhưng supervisor vẫn chạy; stdout CLI chỉ có một JSON object.
- ID native được lưu và dùng đúng khi resume; thiếu capability không launch.
- Output lớn/Unicode chia trang không mất hoặc trùng byte; log stderr không
  deadlock; raw output không tự lọt vào status/wait.
- Worker thất bại/không có report không được báo task done; dữ liệu tokens thiếu
  là null, không tự ghi 0 hoặc suy từ regex không chắc chắn.
- Cancel và timeout dừng cả cây tiến trình giả, giữ output, nhả lock sau khi dừng;
  cancel cạnh tranh với hoàn tất không đổi terminal state đã commit.
- Crash trước/sau commit, sau spawn/trước receipt và giữa artifact/terminal commit
  không tự tạo worker thứ hai. PID tái sử dụng không bị kill nhầm.
- Mất supervisor/heartbeat không tự retry; uncertain giữ lock đến khi đối soát.
- Từ workspace có dấu và dấu cách, gọi executable đã cài bằng argv và truyền
  brief UTF-8 qua stdin. Chuyển cwd rồi gọi `dlg status` với ID vừa nhận. Kiểm tra
  workspace của worker, JSON, exit code và việc tìm lại cùng run.

Smoke test worker thật là bước xác minh riêng khi triển khai, theo quyền của brief
lúc đó; báo cáo rõ CLI version, sandbox thực tế và phần resume/process control còn
chưa kiểm chứng. Không coi kiểm thử fake là bằng chứng worker thật đã hoạt động.
