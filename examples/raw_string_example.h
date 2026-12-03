#ifndef RAW_STRING_EXAMPLE_H
#define RAW_STRING_EXAMPLE_H

// Embeddable C++ example for the ImGuiColorTextEdit lexical engine.
//
// It shows the C++ multi-line raw string support (R"tag(... )tag", u8R/uR/UR/LR
// prefixes, empty and up-to-16-byte delimiters) inside the existing TextEditor
// widget. The editor drives TextEditor::ProcessLexicalWork() once per Render frame
// with the configurable byte budget (default 4096), so a very long raw line is
// colored over several frames instead of one whole-document pass.
//
// Usage inside any existing ImGui frame (no window backend is created here):
//
//   ImGui::Begin("My app");
//   RenderLongRawStringEditor(ImVec2(720.0f, 480.0f));
//   ImGui::End();
//
// The widget owns a single function-local TextEditor instance; call
// RenderLongRawStringWindow() if you want the example to create its own ImGui window.

#include "imgui.h"

void RenderLongRawStringEditor(const ImVec2& aSize = ImVec2(720.0f, 480.0f));
void RenderLongRawStringWindow();

#endif // RAW_STRING_EXAMPLE_H
