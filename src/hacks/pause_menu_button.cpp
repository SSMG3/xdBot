#include "../ui/layers/record_layer.hpp"

#include <Geode/modify/PauseLayer.hpp>

class $modify(xdBotPauseLayerButton, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

#ifdef GEODE_IS_DESKTOP
        if (!Mod::get()->getSavedValue<bool>("menu_show_button"))
            return;
#endif

        auto* sprite = CCSprite::createWithSpriteFrameName("GJ_playBtn2_001.png");
        if (!sprite)
            return;
        sprite->setScale(0.35f);

        auto* btn = CCMenuItemExt::createSpriteExtra(sprite, [](CCMenuItemSpriteExtra*) {
            RecordLayer::openMenu(Mod::get()->getSettingValue<bool>("open_menu_instant"));
        });
        if (!btn)
            return;

        if (auto* menu = typeinfo_cast<CCMenu*>(this->getChildByIDRecursive("right-button-menu"))) {
            menu->addChild(btn);
            menu->updateLayout();
            return;
        }

        auto* menu = CCMenu::create();
        if (!menu)
            return;
        menu->setID("button"_spr);
        auto winSize = CCDirector::sharedDirector()->getWinSize();
        btn->setPosition({winSize.width / 2.f - 26.f, winSize.height / 2.f - 72.f});
        menu->addChild(btn);
        addChild(menu);
    }
};
