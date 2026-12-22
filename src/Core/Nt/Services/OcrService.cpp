#include <CloverNT/Core/Nt/Services/FileMediaInternal.hpp>

#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

using namespace Core::Nt;
using namespace Core::Nt::FileMediaDetail;

namespace {

    [[nodiscard]] auto ParseOcrDetections(v8::Isolate*                 iso,
                                          const v8::Local<v8::Context> c,
                                          const v8::Local<v8::Object>  root) -> OcrResult {
        OcrResult out{};
        if (const auto items = GetProperty(c, root, "result"); items->IsArray()) {
            const auto arr = items.As<v8::Array>();
            out.detections.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> tv;
                if (!arr->Get(c, i).ToLocal(&tv) || !tv->IsObject()) {
                    continue;
                }
                const auto to   = tv.As<v8::Object>();
                const auto line = ToUtf8(iso, GetProperty(c, to, "text"));
                if (!out.fullText.empty()) {
                    out.fullText += '\n';
                }
                out.fullText += line;
                std::int32_t conf = 0;
                if (const auto scVal = GetProperty(c, to, "score"); !scVal.IsEmpty() && scVal->IsNumber()) {
                    const double d = scVal->NumberValue(c).FromMaybe(0.0);
                    conf           = d <= 1.0 ? static_cast<std::int32_t>(std::lround(d * 100.0))
                                              : static_cast<std::int32_t>(std::lround(d));
                } else if (const auto sc = ToUtf8(iso, scVal); !sc.empty()) {
                    try {
                        const double d = std::stod(sc);
                        conf           = d <= 1.0 ? static_cast<std::int32_t>(std::lround(d * 100.0))
                                                  : static_cast<std::int32_t>(std::lround(d));
                    } catch (...) {}
                }
                out.detections.push_back(OcrTextDetection{
                        .text       = line,
                        .confidence = conf,
                });
            }
        }
        return out;
    }

} // namespace

auto OcrService::ocrImage(std::string imageFile) const -> Async::Future<OcrResult> {
    auto resolved = co_await ResolveMediaResourceAsync(std::move(imageFile), "jpg");
    if (!resolved) {
        co_return Unexpected(resolved.error());
    }
    const std::string localPath = PathToUtf8(resolved->localPath);

    auto primary = co_await CallKernel<OcrResult>(
            "RichMediaService",
            "getScreenOCR",
            [localPath](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, localPath));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v->IsObject() ? ParseOcrDetections(iso, c, v.As<v8::Object>()) : OcrResult{};
            });
    if (primary) {
        co_return std::move(*primary);
    }

    auto fallback = co_await CallKernel<OcrResult>(
            "NodeMiscService",
            "wantWinScreenOCR",
            [localPath](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, localPath));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v->IsObject() ? ParseOcrDetections(iso, c, v.As<v8::Object>()) : OcrResult{};
            });
    if (fallback) {
        co_return std::move(*fallback);
    }
    co_return Unexpected(primary.error());
}

} // namespace CloverNT::Nt
