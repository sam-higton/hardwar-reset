#pragma once
// The launcher's interface is a set of pages; a page is a list of rows. pages.cpp says what the
// rows are and what they change; app.cpp draws them and handles mouse, keyboard and controller.
#include <functional>
#include <string>
#include <vector>

namespace hw::launcher {

struct Row {
    enum Kind { Header, Info, Choice, Toggle, Slider, Button, Text, PadView };
    Kind kind = Info;
    std::wstring label;
    std::wstring value;   // Info and Button: text at the right
    std::wstring help;    // shown at the bottom while the row has the focus
    int status = 0;       // Info: 0 plain, 1 good, 2 attention, 3 problem
    bool enabled = true;
    bool primary = false; // Button: drawn as the main action

    // Choice (and Toggle, as 0/1)
    std::vector<std::wstring> options;
    std::function<int()> get;
    std::function<void(int)> set;

    // Slider
    float lo = 0, hi = 1, step = 0.05f;
    std::function<float()> getf;
    std::function<void(float)> setf;
    std::function<std::wstring(float)> format;

    // Button
    std::function<void()> act;

    // Text
    std::function<std::wstring()> gets;
    std::function<void(const std::wstring&)> sets;

    // PadView: what each of the controller's inputs does in flight, for the labels beside the
    // picture (one entry per input of common/padmap.h; empty = nothing)
    std::vector<std::wstring> padBase, padShift;
    std::wstring padShiftTap;    // a short press of the second-layer button on its own
    int padShiftInput = -1;      // which input is the second-layer button, -1 = none
    bool padSteerLeft = false;   // the left stick steers

    // what the row shows now (filled in by app.cpp after the pages are built)
    int cur = 0;
    float curf = 0;
    std::wstring curs;
};

struct Page {
    std::wstring title;
    std::vector<Row> rows;
};

// pages.cpp
void BuildPages(std::vector<Page>& pages);

// app.cpp, for the rows' actions
void PlayGame(const std::wstring& arguments);   // starts the game and steps aside until it ends
void Notify(const std::wstring& message);       // a line at the bottom for a few seconds
void GoToPage(int index);
bool ChooseFolder(const std::wstring& startIn, std::wstring& chosen);   // the system's folder picker; false when cancelled

}  // namespace hw::launcher
