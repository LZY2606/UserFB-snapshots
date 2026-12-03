// Embeddable long raw-string example for ImGuiColorTextEdit.
//
// Build together with TextEditor.cpp and the vendored Dear ImGui sources (same
// include flags as task_support/run.sh). This file intentionally defines no main()
// and no window backend: RenderLongRawStringEditor() is a widget you place inside
// your own ImGui frame, and RenderLongRawStringWindow() is a thin demo window.
#include "raw_string_example.h"

#include <string>

#include "TextEditor.h"

namespace
{
	// The demonstrated C++ source: several raw-string forms, quotes and fake
	// comment markers inside raw bodies (all literal), UTF-8 content, and one
	// deliberately very long raw line so the frame-budgeted scan is visible.
	std::string BuildLongRawSource()
	{
		std::string source;
		source += "// Long raw-string example for the incremental lexical scanner.\n";
		source += "// Everything between a raw opener and its exact )delimiter\" is String,\n";
		source += "// including quotes, backslashes, /* and // markers and UTF-8 bytes.\n\n";

		source += "auto script = R\"script(\n";
		source += "  const note = \"a quoted string inside the raw body\";\n";
		source += "  const fakeBlock = /* this is NOT a comment */;\n";
		source += "  const fakeLine = // this is NOT a line comment either;\n";
		source += "  const backslash = '\\' is literal too: \\n \\t;\n";
		source += "  const utf8 = \"\\xE4\\xB8\\xAD\\xE6\\x96\\x87\"; // 中文\n";
		source += "  const longLine = \"";
		// A single ~6 KB raw content line: with the default 4096 byte/frame budget
		// the scanner stops mid-line and resumes on later Render calls.
		source.append(6000, 'x');
		source += "\";\n";
		source += ")script\";\n\n";

		source += "auto emptyDelim = R\"(any \"quote\" and /* marker */ are literal)\";\n";
		source += "auto tagged16 = R\"ABCDEFGHIJKLMNOP(body with \"quotes\" and /* fake */)ABCDEFGHIJKLMNOP\";\n";
		source += "auto utf8Prefix = u8R\"u8(中文 raw body /* still raw */)u8\";\n";
		source += "auto widePrefix = LR\"L(body)L\";\n";
		source += "\n";
		source += "int main() {\n";
		source += "    // Real C++ after the raw literals is colored normally.\n";
		source += "    return 0;\n";
		source += "}\n";
		return source;
	}

	TextEditor& ExampleEditor()
	{
		static TextEditor editor;
		static bool initialized = false;
		if (!initialized)
		{
			editor.SetLanguageDefinition(TextEditor::LanguageDefinition::CPlusPlus());
			editor.SetText(BuildLongRawSource());
			// Default is 4096; applications may tune it, e.g. SetLexicalByteBudget(8192).
			editor.SetLexicalByteBudget(4096);
			initialized = true;
		}
		return editor;
	}
}

void RenderLongRawStringEditor(const ImVec2& aSize)
{
	TextEditor& editor = ExampleEditor();
	// Render() drives ProcessLexicalWork(mLexicalByteBudget) once per frame and draws
	// only lines already published by the current generation; unfinished lines render
	// as Default until their complete row is ready.
	editor.Render("LongRawStringExample", aSize);
}

void RenderLongRawStringWindow()
{
	ImGui::SetNextWindowSize(ImVec2(860.0f, 620.0f), ImGuiCond_FirstUseEver);
	if (ImGui::Begin("Long raw string example"))
	{
		ImGui::TextUnformatted("C++ raw strings are scanned incrementally; the long line colors over several frames.");
		RenderLongRawStringEditor(ImVec2(0.0f, -ImGui::GetTextLineHeightWithSpacing() * 2.0f));
	}
	ImGui::End();
}
