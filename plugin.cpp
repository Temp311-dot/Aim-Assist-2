// HoldToSneak - controle: segurar B entra/sai do stealth, toque em B abre o menu normal.
#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>

namespace
{
	constexpr float         kHoldSeconds = 0.35f;  // tempo segurando B
	constexpr std::uint32_t kPadB = 0x2000;        // B no XInput

	bool IsPadB(const RE::ButtonEvent* b)
	{
		return b && b->GetDevice() == RE::INPUT_DEVICE::kGamepad && b->GetIDCode() == kPadB;
	}

	bool IsTweenMenuEvent(const RE::ButtonEvent* b)
	{
		return b->QUserEvent() == RE::UserEvents::GetSingleton()->tweenMenu;
	}

	bool InGameplay()
	{
		auto ui = RE::UI::GetSingleton();
		auto controls = RE::ControlMap::GetSingleton();
		return ui && controls && !ui->GameIsPaused() &&
		       !ui->IsMenuOpen(RE::DialogueMenu::MENU_NAME) &&
		       controls->IsMenuControlsEnabled();
	}

	void ToggleSneak()
	{
		auto pc = RE::PlayerControls::GetSingleton();
		auto controls = RE::ControlMap::GetSingleton();
		if (!pc || !pc->sneakHandler || !controls->IsSneakingControlsEnabled()) {
			return;
		}
		// simula o botao de furtividade do proprio jogo
		auto ev = RE::ButtonEvent::Create(RE::INPUT_DEVICE::kGamepad,
			RE::UserEvents::GetSingleton()->sneak, kPadB, 1.0f, 0.0f);
		pc->sneakHandler->ProcessButton(ev, &pc->data);
		RE::free(ev);
	}

	void OpenTweenMenu()
	{
		if (auto queue = RE::UIMessageQueue::GetSingleton()) {
			queue->AddMessage(RE::TweenMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kShow, nullptr);
		}
	}

	class InputWatch : public RE::BSTEventSink<RE::InputEvent*>
	{
	public:
		RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* a_events,
			RE::BSTEventSource<RE::InputEvent*>*) override
		{
			if (!a_events) {
				return RE::BSEventNotifyControl::kContinue;
			}
			for (auto e = *a_events; e; e = e->next) {
				auto b = e->AsButtonEvent();
				if (!IsPadB(b)) {
					continue;
				}
				if (b->IsDown()) {
					// so vale se o aperto comecou durante o jogo
					tracking = IsTweenMenuEvent(b) && InGameplay();
					fired = false;
				}
				if (!tracking) {
					continue;
				}
				if (!InGameplay()) {
					tracking = false;
				} else if (b->IsUp()) {
					tracking = false;
					if (!fired) {
						OpenTweenMenu();  // foi so um toque
					}
				} else if (!fired && b->HeldDuration() >= kHoldSeconds) {
					fired = true;
					ToggleSneak();
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}

	private:
		bool tracking = false;
		bool fired = false;
	};

	InputWatch g_watch;

	// impede o jogo de abrir o menu assim que B e apertado
	struct MenuOpenHook
	{
		static bool Thunk(RE::MenuOpenHandler* a_this, RE::InputEvent* a_event)
		{
			auto b = a_event ? a_event->AsButtonEvent() : nullptr;
			if (IsPadB(b) && IsTweenMenuEvent(b) && InGameplay()) {
				return false;
			}
			return func(a_this, a_event);
		}
		static inline REL::Relocation<decltype(Thunk)> func;

		static void Install()
		{
			REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_MenuOpenHandler[0] };
			func = vtbl.write_vfunc(0x1, Thunk);  // CanProcess
		}
	};

	void OnMessage(SKSE::MessagingInterface::Message* a_msg)
	{
		if (a_msg->type == SKSE::MessagingInterface::kDataLoaded) {
			if (auto input = RE::BSInputDeviceManager::GetSingleton()) {
				input->AddEventSink(&g_watch);
				MenuOpenHook::Install();
			}
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse);
	return SKSE::GetMessagingInterface()->RegisterListener(OnMessage);
}
