#pragma once
class CView;
namespace enhanced::windows {
  bool Install();
  void Prepare(const CView& view);
  void Forget();
  bool Command(const char* text);
}
