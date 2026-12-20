#include "embedded.hpp"
#include <spdlog/spdlog.h>

#include <chat.h>
#include <llama-cpp.h>
#include <sampling.h>
#include <unicode.h>
#include <algorithm>
#include <filesystem>
#include <cstdlib>

#include <memory>
#include <stdexcept>
#include <string_view>

using Json = nlohmann::json;
namespace {
struct Model {
    llama_model_ptr model;
    llama_context_ptr context;
    common_chat_templates_ptr templates;
    llama_tokens cached;
    ModelOptions options;
    std::atomic<bool> &cancelled;

    // ─────────────────────────────────────
    Model(const ModelOptions &options, std::atomic<bool> &cancelled)
        : options(options), cancelled(cancelled) {

        if (!std::filesystem::is_regular_file(options.path)) {
            throw std::invalid_argument("The selected GGUF is not a regular file.");
        }
        auto params = llama_model_default_params();
        params.n_gpu_layers = 999;
        params.progress_callback_user_data = &cancelled;
        params.progress_callback = [](float, void *data) {
            return !static_cast<std::atomic<bool> *>(data)->load();
        };
        model.reset(llama_model_load_from_file(options.path.c_str(), params));
        if (!model) {
            throw std::runtime_error("Cannot load " + options.path +
                                     ". Check the model path and available memory");
        }
        if (!llama_model_chat_template(model.get(), nullptr)) {
            throw std::runtime_error("GGUF is missing its chat template");
        }
        templates = common_chat_templates_init(model.get(), "");
        auto settings = llama_context_default_params();
        settings.n_ctx = options.context;
        // Only the final token of a batch needs logits, even for a long prompt.
        settings.n_outputs_max = 1;
        settings.n_batch = 512;
        settings.n_ubatch = 256;
        settings.flash_attn_type = LLAMA_FLASH_ATTN_TYPE_AUTO;
        settings.offload_kqv = true;
        settings.op_offload = true;
        settings.n_threads = settings.n_threads_batch = options.threads;
        settings.abort_callback_data = &cancelled;
        settings.abort_callback = [](void *data) {
            return static_cast<std::atomic<bool> *>(data)->load();
        };
        context.reset(llama_init_from_model(model.get(), settings));
        if (!context) {
            throw std::runtime_error("Cannot initialize llama.cpp context");
        }
    }

    // ─────────────────────────────────────
    Json Generate(const Json &messages, const Json &tools, const Output &output,
                  const std::string &schema) {
        const auto *vocab = llama_model_get_vocab(model.get());
        auto *ctx = context.get();
        common_chat_templates_inputs inputs;
        inputs.messages = common_chat_msgs_parse_oaicompat(common_json::parse(messages.dump()));
        inputs.tools = common_chat_tools_parse_oaicompat(common_json::parse(tools.dump()));
        inputs.enable_thinking = false;
        inputs.json_schema = schema;
        inputs.reasoning_format = COMMON_REASONING_FORMAT_AUTO;
        inputs.parallel_tool_calls = true;
        common_chat_session session(templates.get(), vocab, inputs);
        if (!tools.empty() && session.format() == COMMON_CHAT_FORMAT_CONTENT_ONLY) {
            throw std::runtime_error("GGUF template does not support tool calling");
        }

        // Only the template can insert special tokens, never user or website text.
        llama_tokens tokens;
        if (llama_vocab_get_add_bos(vocab)) {
            tokens.push_back(llama_vocab_bos(vocab));
        }
        for (const auto &part : session.prompt().parts) {
            auto piece = common_tokenize(vocab, part.text, false, !part.is_input());
            tokens.insert(tokens.end(), piece.begin(), piece.end());
        }
        if (llama_vocab_get_add_eos(vocab)) {
            tokens.push_back(llama_vocab_eos(vocab));
        }
        if (tokens.empty() || tokens.size() >= llama_n_ctx(ctx)) {
            throw std::runtime_error(
                "Prompt does not fit in context. Increase context size or shorten your prompt");
        }

        common_params_sampling sampling;
        sampling.temp = options.temperature;
        sampling.top_k = options.topK;
        sampling.top_p = options.topP;
        session.apply_sampling(sampling);
        common_sampler_ptr sampler(common_sampler_init(model.get(), sampling));
        if (!sampler) {
            throw std::runtime_error("Cannot initialize sampler");
        }

        // Hybrid Qwen models cannot rewind their recurrent state arbitrarily.
        // Reuse a completed prefix only if the chat template reproduced it exactly.
        auto memory = llama_get_memory(ctx);
        const bool match =
            !cached.empty() && cached.size() < tokens.size() &&
            std::equal(cached.begin(), cached.end(), tokens.begin()) &&
            llama_memory_seq_pos_max(memory, 0) + 1 == static_cast<llama_pos>(cached.size());
        const size_t reused = match ? cached.size() : 0;
        cached.clear();
        if (!match && llama_memory_seq_pos_max(memory, 0) >= 0) {
            llama_memory_clear(memory, true);
        }

        llama_batch_ext_ptr batch(llama_batch_ext_init(ctx));
        llama_pos position = static_cast<llama_pos>(reused);
        auto decode = [&](const llama_token *data, size_t count) {
            if (cancelled) {
                throw std::runtime_error("Cancelled");
            }
            llama_batch_ext_clear(batch.get());
            for (size_t i = 0; i < count; ++i) {
                auto index = llama_batch_ext_add_token(batch.get(), 0, data[i]);
                llama_batch_ext_set_pos(batch.get(), index, &position);
                ++position;
            }
            llama_batch_ext_set_output_logits(batch.get(), count - 1, true);
            if (llama_process(ctx, LLAMA_PROCESS_TYPE_DECODE, batch.get()) != 0) {
                throw std::runtime_error("Token decoding failed");
            }
        };
        const size_t capacity = llama_n_batch(ctx);
        for (size_t i = reused; i < tokens.size(); i += capacity) {
            decode(tokens.data() + i, std::min(capacity, tokens.size() - i));
        }

        size_t printed = 0;
        auto display = [&](const common_chat_msg &msg) {
            if (msg.content.size() > printed) {
                // A token can end in the middle of a multi-byte UTF-8 character.
                if (!common_utf8_is_complete(msg.content)) {
                    return;
                }
                output(msg.content.substr(printed));
                printed = msg.content.size();
            }
        };
        for (size_t pos = tokens.size();; ++pos) {
            auto token = common_sampler_sample(sampler.get(), ctx, -1);
            if (llama_vocab_is_eog(vocab, token)) {
                break;
            }
            if (pos >= llama_n_ctx(ctx)) {
                throw std::runtime_error("Generation reached the context limit");
            }
            common_sampler_accept(sampler.get(), token, true);
            common_chat_input chunk;
            chunk.append(common_token_to_piece(vocab, token), token);
            display(session.feed(chunk));
            decode(&token, 1);
            tokens.push_back(token);
        }
        const auto &msg = session.finish();
        display(msg);
        if (printed) {
            output("\n");
        }
        cached = std::move(tokens);

        Json reply = {{"role", "assistant"}, {"content", msg.content}};
        for (const auto &call : msg.tool_calls) {
            auto args = Json::parse(call.arguments, nullptr, false);
            if (!args.is_object()) {
                throw std::invalid_argument("Malformed model tool arguments.");
            }
            Json item = {{"type", "function"},
                         {"function", {{"name", call.name}, {"arguments", std::move(args)}}}};
            if (!call.id.empty()) {
                item["id"] = call.id;
            }
            reply["tool_calls"].push_back(std::move(item));
        }
        return reply;
    }
};

} // namespace

// ─────────────────────────────────────
Chat EmbeddedModel::Load(const ModelOptions &options, std::atomic<bool> &cancelled) {
    [[maybe_unused]] static const bool initialized = [] {
        llama_log_set(
            [](ggml_log_level level, const char *text, void *) {
                if (level == GGML_LOG_LEVEL_ERROR) {
                    spdlog::debug("llama.cpp: {}", text);
                }
            },
            nullptr);
        llama_backend_init();
        std::atexit(llama_backend_free);
        return true;
    }();
    return
        [model = std::make_shared<Model>(options, cancelled)](
            const Json &messages, const Json &tools, const Output &output,
            const std::string &schema) { return model->Generate(messages, tools, output, schema); };
}
