#include "mf_page.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>

#include <windows.h>

#include "F4SE/F4SE.h"
#include "settings.h"
#include "sr_status.h"

// F4SR page in F4SE Menu Framework (Nexus 105090). Optional: nothing happens
// unless F4SEMenuFramework.dll is loaded. The page draws through the cimgui
// functions the framework exports (resolved by name, no link-time dependency)
// and saves to the MCM settings file, so the MCM, the framework's MCM layer and
// this page stay in step; FramePipeline::WatchMcmSettings applies a change the
// same way as an MCM change. Labels, options and help follow
// package/Data/MCM/Config/f4sr/config.json.

namespace f4sr::mf_page
{
	namespace
	{
		struct Vec2
		{
			float x, y;
		};
		struct Vec4
		{
			float x, y, z, w;
		};
		using RenderFn = void(__stdcall*)();
		using FormatV = void (*)(const char*, va_list);

		// Dear ImGui 1.90 constants used below.
		constexpr int kColText = 0;                      // ImGuiCol_Text
		constexpr int kSliderAlwaysClamp = 1 << 4;       // ImGuiSliderFlags_AlwaysClamp
		constexpr int kTableSizingStretchProp = 3 << 13; // ImGuiTableFlags_SizingStretchProp
		constexpr int kTableNoSavedSettings = 1 << 4;    // ImGuiTableFlags_NoSavedSettings
		constexpr int kColumnWidthFixed = 1 << 4;        // ImGuiTableColumnFlags_WidthFixed
		constexpr int kColumnWidthStretch = 1 << 3;      // ImGuiTableColumnFlags_WidthStretch

		struct Api
		{
			void (*addSectionItem)(const char*, RenderFn);
			bool (*checkbox)(const char*, bool*);
			bool (*combo)(const char*, int*, const char* const[], int, int);
			bool (*sliderFloat)(const char*, float*, float, float, const char*, int);
			void (*textUnformatted)(const char*, const char*);
			void (*separatorText)(const char*);
			void (*sameLine)(float, float);
			void (*beginDisabled)(bool);
			void (*endDisabled)();
			bool (*deactivatedAfterEdit)();
			FormatV setItemTooltipV;
			bool (*beginTable)(const char*, int, int, Vec2, float);
			void (*endTable)();
			void (*tableNextRow)(int, float);
			bool (*tableNextColumn)();
			void (*tableSetupColumn)(const char*, int, float, unsigned);
			void (*pushStyleColor)(int, Vec4);
			void (*popStyleColor)(int);
			void (*spacing)();
			void (*calcTextSize)(Vec2*, const char*, const char*, bool, float);
			FormatV textWrappedV;
		};
		Api api{};

		constexpr Vec4 kWarn{ 1.0f, 0.72f, 0.30f, 1.0f };
		constexpr Vec4 kRestart{ 0.55f, 0.80f, 1.0f, 1.0f };
		constexpr Vec4 kDim{ 0.62f, 0.62f, 0.62f, 1.0f };

		void CallV(FormatV fn, const char* fmt, ...)
		{
			va_list args;
			va_start(args, fmt);
			fn(fmt, args);
			va_end(args);
		}

		// The text goes in as the format string when it has no '%', so the
		// framework's automatic translation can match it.
		void Formatted(FormatV fn, const char* text)
		{
			if (std::strchr(text, '%')) CallV(fn, "%s", text);
			else CallV(fn, text);
		}

		void Tooltip(const char* help) { Formatted(api.setItemTooltipV, help); }

		void Colored(const Vec4& color, const char* text)
		{
			api.pushStyleColor(kColText, color);
			api.textUnformatted(text, nullptr);
			api.popStyleColor(1);
		}

		void Wrapped(const Vec4& color, const char* text)
		{
			api.pushStyleColor(kColText, color);
			Formatted(api.textWrappedV, text);
			api.popStyleColor(1);
		}

		// After the control on the same line: why it waits or is greyed out.
		void Note(const Vec4& color, const char* text)
		{
			api.sameLine(0.0f, -1.0f);
			Colored(color, text);
		}

		// The MCM file's values, re-read when the file changes (checked twice a second).
		struct Cache
		{
			Settings requested;
			std::uint64_t writeTime{};
			ULONGLONG checked{};
			bool valid{};
		};
		Cache cache;

		void Refresh()
		{
			const auto now = GetTickCount64();
			if (cache.valid && now - cache.checked < 500) return;
			cache.checked = now;
			const auto t = McmSettingsWriteTime();
			if (cache.valid && t == cache.writeTime) return;
			cache.writeTime = t;
			cache.requested = RequestedSettings();
			cache.valid = true;
		}

		void Save(const char* key, const std::string& value)
		{
			WriteMcmValue(key, value.c_str());
			cache.checked = 0;  // pick up the new write time on the next frame
		}

		bool Toggle(const char* label, const char* key, bool& value, const char* help)
		{
			bool v = value;
			const bool changed = api.checkbox(label, &v);
			Tooltip(help);
			if (changed) {
				value = v;
				Save(key, v ? "1" : "0");
			}
			return changed;
		}

		// `offset`: the stored value is the index plus this (the multiplier keeps 1..3 in memory).
		bool Choice(const char* label, const char* key, int& value, const char* const items[], int count, const char* help, int offset = 0)
		{
			int index = std::clamp(value - offset, 0, count - 1);
			const bool changed = api.combo(label, &index, items, count, -1);
			Tooltip(help);
			if (changed) {
				value = index + offset;
				Save(key, std::to_string(index));
			}
			return changed;
		}

		void Status()
		{
			// Rebuilt twice a second: the panel text a presenter built lately, or
			// else the rows that need no frame counters.
			static std::string text;
			static ULONGLONG built{};
			if (const auto now = GetTickCount64(); built == 0 || now - built >= 500) {
				built = now;
				text = sr_status::PublishedText(2500);
				if (text.empty()) {
					std::uint64_t previous{};
					text = sr_status::Compose("", "", 0.0, previous);
				}
			}
			api.separatorText("Status");
			if (!api.beginTable("##f4sr_status", 2, kTableSizingStretchProp | kTableNoSavedSettings, Vec2{ 0.0f, 0.0f }, 0.0f)) return;
			// An explicit width: auto-fit measures wrapped text in the framework's pages and
			// collapses the column to one character.
			Vec2 labelSize{};
			api.calcTextSize(&labelSize, "FrameGen  ", nullptr, false, -1.0f);
			api.tableSetupColumn("##label", kColumnWidthFixed, labelSize.x, 0);
			api.tableSetupColumn("##value", kColumnWidthStretch, 0.0f, 0);
			for (size_t start = 0; start < text.size();) {
				const size_t end = (std::min)(text.find('\n', start), text.size());
				std::string line = text.substr(start, end - start);
				start = end + 1;
				// The in-game panel's own close hint does not apply here.
				if (line.empty() || line.find("this panel closes") != std::string::npos) continue;
				std::string label, value;
				if (line[0] == '#') {
					value = line.substr(1);
				} else if (const size_t tab = line.find('\t'); tab != std::string::npos) {
					label = line.substr(0, tab);
					value = line.substr(tab + 1);
				} else {
					value = line;
				}
				const Vec4* color = nullptr;
				if (!value.empty() && (value[0] == '!' || value[0] == '^')) {
					color = value[0] == '!' ? &kWarn : &kRestart;
					value.erase(0, 1);
				}
				api.tableNextRow(0, 0.0f);
				api.tableNextColumn();
				if (!label.empty()) Colored(kDim, label.c_str());
				api.tableNextColumn();
				if (color) Colored(*color, value.c_str());
				else api.textUnformatted(value.c_str(), nullptr);
			}
			api.endTable();
		}

		void __stdcall Render()
		{
			sr_status::PageShown();
			Refresh();
			auto& r = cache.requested;
			const Settings& start = StartupSettings();

			Status();

			api.spacing();
			api.separatorText("Upscaling");
			Toggle("Upscaling", "bEnableUpscaling", r.enableUpscaling, "Turns F4SR upscaling on or off.");

			static constexpr const char* kPipeline[]{ "Classic", "UI Native (recommended)" };
			const bool fsrFg = r.frameGenEngine == 0;
			api.beginDisabled(fsrFg);
			Choice("Render Pipeline", "iPipeline", r.pipeline, kPipeline, 2,
				"UI Native: the game and ENB render at the Render Resolution, the UI at full resolution. Faster, sharper UI. "
				"Needs the XeSS-FG engine (FSR-FG uses Classic). Needs a restart.");
			api.endDisabled();
			// A UI Native failure switches the setting back itself; its alert explains that.
			if (fsrFg) Note(kDim, "Classic with FSR-FG");
			else if (r.pipeline != start.pipeline && !r.pipelineFellBack) Note(kRestart, "after a restart");

			static constexpr const char* kBackend[]{ "FSR 3.1", "FSR 4.1", "XeSS" };
			api.beginDisabled(!r.enableUpscaling);
			Choice("Upscaler", "iBackend", r.backend, kBackend, 3,
				"FSR 4.1: best image, highest GPU cost. FSR 3.1: lightest. XeSS: runs on any GPU.");
			api.endDisabled();

			static constexpr const char* kQuality[]{ "Native (AA only)", "Quality (67%)", "Balanced (59%)", "Performance (50%)" };
			Choice("Render Resolution", "iQualityMode", r.qualityMode, kQuality, 4,
				"Lower = more FPS, softer image. Native = AA only. Applies in gameplay; the status above says if a restart is needed.");

			api.beginDisabled(!r.enableUpscaling || r.backend == 2);
			float sharpness = r.sharpness;
			api.sliderFloat("Sharpening", &sharpness, 0.0f, 1.0f, "%.2f", kSliderAlwaysClamp);
			Tooltip("FSR sharpening (RCAS); 0 = off. XeSS ignores it. Keep low if ENB also sharpens.");
			if (sharpness != r.sharpness) r.sharpness = std::round(sharpness * 20.0f) / 20.0f;
			// Saved once the slider is let go, not on every step of a drag.
			if (api.deactivatedAfterEdit()) Save("fSharpness", std::format("{:.2f}", r.sharpness));
			api.endDisabled();
			if (r.backend == 2 && r.enableUpscaling) Note(kDim, "not used by XeSS");

			Toggle("Transparency Mask", "bReactiveMask", r.reactiveMask,
				"Stops particles, fire, glass and water from smearing. Recommended on. Turning it on needs a restart.");
			if (r.reactiveMask && !start.reactiveMask) Note(kRestart, "after a restart");

			api.spacing();
			api.separatorText("Frame Generation");
			Toggle("Frame Generation", "bEnableFrameGeneration", r.enableFrameGeneration,
				"Smoother motion, a little more latency. Needs upscaling. If the game started with it off, turning it on needs a restart "
				"(XeSS-FG is not loaded then, which saves VRAM).");

			static constexpr const char* kEngine[]{ "FSR-FG (2X)", "XeSS-FG (2X - 4X, recommended)" };
			Choice("Frame Generation Engine", "iFrameGenEngine", r.frameGenEngine, kEngine, 2,
				"XeSS-FG: 2X-4X, smoother pacing, required for UI Native. FSR-FG: 2X, Classic pipeline only. Needs a restart.");
			if (r.frameGenEngine != start.frameGenEngine) Note(kRestart, "after a restart");

			static constexpr const char* kMultiplier[]{ "2X", "3X", "4X" };
			api.beginDisabled(fsrFg);
			Choice("XeSS-FG Multiplier", "iXeFGMode", r.xefgInterpolations, kMultiplier, 3,
				"Pick it so real FPS x multiplier is near your refresh rate. Higher only adds latency. Applies live.", 1);
			api.endDisabled();

			static constexpr const char* kLatency[]{ "Off", "XeLL", "Anti-Lag 2 (AMD)" };
			Choice("Low Latency", "iLowLatency", r.lowLatency, kLatency, 3,
				"XeLL: default. Anti-Lag 2: AMD only, also works with frame generation off; falls back to XeLL if unavailable. "
				"Off: no latency control. Applies live.");

			api.beginDisabled(fsrFg);
			Toggle("Async Present", "bXeFGAsyncPresent", r.asyncPresent,
				"XeSS-FG presents on a worker thread, so the game does not wait for frame pacing. Try it if the GPU clocks down or GPU usage "
				"stays low with frame generation on (seen on AMD RX 9000). Off by default. Needs a restart.");
			api.endDisabled();
			if (!fsrFg && start.frameGenEngine == 1 && r.asyncPresent != start.asyncPresent) Note(kRestart, "after a restart");

			api.spacing();
			api.separatorText("ReShade");
			Toggle("ReShade Effects Before UI", "bReShadeBeforeUI", r.reshadeBeforeUi,
				"Effects go under the HUD. UI Native: with ENB, before upscaling (exact depth). Screen-fixed overlays may smear.");
			Toggle("ReShade Depth", "bReShadeDepth", r.reshadeDepth,
				"Gives ReShade the game's depth (AO, DOF, fog) under XeSS-FG and at reduced render sizes in Classic. Applies live.");

			api.spacing();
			api.separatorText("Diagnostics");
			Toggle("Status Panel", "bFrameGenOverlay", r.frameGenOverlay,
				"Top-left panel in the game: FPS, upscaler, render size, frame generation, ReShade. Switches live. Errors show it for 30 s even when off.");
			Toggle("Log System Info", "bLogSystemInfo", r.logSystemInfo,
				"Writes GPU, driver, OS, display and related mods (ENB, ReShade, HighFPSPhysicsFix) at the top of f4sr.log for bug reports. "
				"No user or computer names. Applies at the next start.");
			Toggle("FSR Debug View", "bDebugView", r.debugView,
				"Shows FidelityFX's debug view (motion vectors, reactive mask). Troubleshooting only.");
			Toggle("Force History Reset", "bForceReset", r.forceReset,
				"Clears upscaler history every frame. If ghosting goes away, report it with f4sr.log.");
			Toggle("Capture FG Sample Frames", "bFrameGenCapture", r.frameGenCapture,
				"Developer diagnostic: saves frame-generation sample images. May stutter. Leave off.");

			api.spacing();
			Wrapped(kDim, "Same settings as the F4SR MCM page. Hover an option for details.");
		}

		template <class T>
		bool Resolve(HMODULE module, T& out, const char* name, std::string& missing)
		{
			out = reinterpret_cast<T>(GetProcAddress(module, name));
			if (!out) missing += missing.empty() ? name : std::string(", ") + name;
			return out != nullptr;
		}
	}

	void Register()
	{
		static bool done = false;
		if (done) return;
		done = true;
		const HMODULE mf = GetModuleHandleW(L"F4SEMenuFramework.dll");
		if (!mf) return;
		std::string missing;
		Resolve(mf, api.addSectionItem, "AddSectionItem", missing);
		Resolve(mf, api.checkbox, "igCheckbox", missing);
		Resolve(mf, api.combo, "igCombo_Str_arr", missing);
		Resolve(mf, api.sliderFloat, "igSliderFloat", missing);
		Resolve(mf, api.textUnformatted, "igTextUnformatted", missing);
		Resolve(mf, api.separatorText, "igSeparatorText", missing);
		Resolve(mf, api.sameLine, "igSameLine", missing);
		Resolve(mf, api.beginDisabled, "igBeginDisabled", missing);
		Resolve(mf, api.endDisabled, "igEndDisabled", missing);
		Resolve(mf, api.deactivatedAfterEdit, "igIsItemDeactivatedAfterEdit", missing);
		Resolve(mf, api.setItemTooltipV, "igSetItemTooltipV", missing);
		Resolve(mf, api.beginTable, "igBeginTable", missing);
		Resolve(mf, api.endTable, "igEndTable", missing);
		Resolve(mf, api.tableNextRow, "igTableNextRow", missing);
		Resolve(mf, api.tableNextColumn, "igTableNextColumn", missing);
		Resolve(mf, api.tableSetupColumn, "igTableSetupColumn", missing);
		Resolve(mf, api.pushStyleColor, "igPushStyleColor_Vec4", missing);
		Resolve(mf, api.popStyleColor, "igPopStyleColor", missing);
		Resolve(mf, api.spacing, "igSpacing", missing);
		Resolve(mf, api.calcTextSize, "igCalcTextSize", missing);
		Resolve(mf, api.textWrappedV, "igTextWrappedV", missing);
		if (!missing.empty()) {
			F4SE::log::warn("f4sr: F4SE Menu Framework is loaded but lacks {}; no F4SR page (the MCM page still works)", missing);
			return;
		}
		api.addSectionItem("F4SR/Settings", &Render);
		F4SE::log::info("f4sr: F4SE Menu Framework page added (F4SR > Settings)");
	}
}
