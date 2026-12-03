#include <string>
#include <vector>
#include <array>
#include <memory>
#include <unordered_set>
#include <unordered_map>
#include <map>
#include <regex>
#include "imgui.h"
#ifdef STARTING_POINT
#define private public
#endif
#include "TextEditor.h"
#ifdef STARTING_POINT
#undef private
#endif
#include <cassert>
#include <cstdio>
int main() {
  ImGui::CreateContext(); auto &io=ImGui::GetIO(); io.IniFilename=nullptr;
  io.DisplaySize=ImVec2(800,600); io.DeltaTime=1.0f/60;
  unsigned char *pixels; int w,h; io.Fonts->GetTexDataAsRGBA32(&pixels,&w,&h);
  TextEditor normal; normal.SetLanguageDefinition(TextEditor::LanguageDefinition::CPlusPlus());
  normal.SetText("/* comment\ncontinued */\nint value = 7;"); 
#ifdef STARTING_POINT
  normal.ColorizeInternal();
  assert(normal.mLines[0][0].mMultiLineComment);
  assert(normal.mLines[1][0].mMultiLineComment);
  assert(!normal.mLines[2][0].mMultiLineComment);
#endif
  TextEditor e; e.SetLanguageDefinition(TextEditor::LanguageDefinition::CPlusPlus());
  e.SetText(R"fixture(auto text = R"tag(a " /* fake
still )tag";
int number = 7;)fixture");
  #ifdef STARTING_POINT
  e.ColorizeInternal();
  assert(!e.mCheckComments);
  assert(e.mLines[1][0].mMultiLineComment);
  assert(e.mLines[2][0].mMultiLineComment);
  #endif
  normal.SetSelection({2,0},{2,3}); assert(normal.GetSelectedText()=="int");
  normal.Delete(); assert(normal.GetTextLines()[2]==" value = 7;");
  normal.Undo(); assert(normal.GetTextLines()[2]=="int value = 7;");
  for(int i=0;i<3;++i) { ImGui::NewFrame(); ImGui::Begin("Editor"); e.Render("Code",ImVec2(600,350)); ImGui::End(); ImGui::Render(); }
  assert(ImGui::GetDrawData()->TotalVtxCount>0);
  #ifdef STARTING_POINT
  std::printf("BASELINE lexical normal_comment=ok edit_undo=ok raw_tail_as_comment=observed vertices=%d\n",ImGui::GetDrawData()->TotalVtxCount);
  #else
  std::printf("NORMAL editor edit_undo=ok vertices=%d\n",ImGui::GetDrawData()->TotalVtxCount);
  #endif
  ImGui::DestroyContext();
}
