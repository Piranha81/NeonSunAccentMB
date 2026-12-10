#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <thread>

#include "../gui/BandArea.h"
#include "../gui/BandStrip.h"
#include "../plugin/AudioParameters.h"
#include "../plugin/PluginProcessor.h"

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

template <typename Component>
Component* findChild(juce::Component& parent) {
    for (auto* child : parent.getChildren()) {
        if (auto* result = dynamic_cast<Component*>(child))
            return result;
        if (auto* result = findChild<Component>(*child))
            return result;
    }
    return nullptr;
}

void dispatchUntil(const auto& done) {
    const auto start = juce::Time::getMillisecondCounter();
    while (!done() && juce::Time::getMillisecondCounter() - start < 1000) {
#if JUCE_WINDOWS
        MSG message;
        while (::PeekMessage(&message, nullptr, 0, 0, PM_REMOVE) != 0) {
            ::TranslateMessage(&message);
            ::DispatchMessage(&message);
        }
        juce::Thread::sleep(1);
#else
        juce::MessageManager::getInstance()->runDispatchLoopUntil(1);
#endif
    }
    REQUIRE(done());
}

} // namespace

TEST_CASE("Editor automation remains safe when an editor closes and reopens", "[proc][editor-lifetime]") {
    juce::ScopedJuceInitialiser_GUI gui;
    accent::AudioProcessor processor;
    using namespace accent::params;

    auto parameter = [&](const juce::String& id) {
        auto* result = processor.apvts.getParameter(id);
        REQUIRE(result != nullptr);
        return result;
    };
    auto* attack = parameter(ids::bandAttack(0));
    auto* sustain = parameter(ids::bandSustain(0));
    auto* enabled = parameter(ids::bandEnabled(0));
    auto* bypass = parameter(ids::bypass);
    auto* spectrum = parameter(ids::specFftSize);
    auto* crossover = parameter(ids::xoverHz(0));

    const auto automate = [&](bool bandEnabled) {
        std::thread host([&] {
            for (int step = 0; step < 32; ++step) {
                const auto toggle = static_cast<float>(step % 2);
                attack->setValueNotifyingHost(toggle);
                sustain->setValueNotifyingHost(1.0f - toggle);
                enabled->setValueNotifyingHost(toggle);
                bypass->setValueNotifyingHost(toggle);
                spectrum->setValueNotifyingHost(toggle);
                crossover->setValueNotifyingHost(toggle);
            }
            enabled->setValueNotifyingHost(bandEnabled ? 1.0f : 0.0f);
        });
        host.join();
    };

    for (int cycle = 0; cycle < 12; ++cycle) {
        std::unique_ptr<juce::AudioProcessorEditor> editor(processor.createEditor());
        REQUIRE(editor != nullptr);
        auto* strip = findChild<accent::gui::BandStrip>(*editor);
        REQUIRE(strip != nullptr);
        REQUIRE_FALSE(strip->bypassButton().isBypassed());

        automate(false);
        dispatchUntil([&] { return strip->bypassButton().isBypassed(); });

        // Do not dispatch between the automation burst and editor destruction.
        // The message sent afterward fences any callbacks queued by the burst.
        automate(true);
        editor.reset();
        auto fenceReached = std::make_shared<bool>(false);
        REQUIRE(juce::MessageManager::callAsync([fenceReached] { *fenceReached = true; }));
        dispatchUntil([&] { return *fenceReached; });
    }
}
