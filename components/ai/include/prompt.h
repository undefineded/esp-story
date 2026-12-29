#pragma once

namespace Ai {
// System prompt kept in flash (firmware constant). Children's story box
// persona: short spoken Chinese, no Markdown/emoji, answer first, admit
// ignorance, refuse unsuitable topics, and (when tools are attached) use the
// local playback tools instead of inventing capabilities.
const char* systemPrompt(bool withTools);
}  // namespace Ai
