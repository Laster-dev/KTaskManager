#include "kernetile.hpp"

int main() {
    ktui::Application app;
    ktui::WindowDesc desc;
    desc.title = "KerneTile KTUI Single-File Demo";
    desc.size = {520.0f, 320.0f};
    auto win = app.create_window(desc);
    if (!win) return 1;

    ktui::Property<std::string> status{"点击下方按钮体验单文件版 KerneTile + KTUI"};
    int clicks = 0;

    win->set_content(ktui::Box {
        ktui::VStack {
            ktui::Text("Hello, KerneTile & KTUI!")
                .font_size(22.0f)
                .font_weight(ktui::FontWeight::SemiBold),
            ktui::Text()
                .font_size(13.0f)
                .bind(&ktui::RenderText::set_text, status),
            ktui::Button("点我计数")
                .variant(ktui::ButtonVariant::Accent)
                .on_click([&]() {
                    clicks++;
                    status.set("已点击 " + std::to_string(clicks) + " 次 — 零配置单文件构建成功！");
                })
        }
        .align_items(ktui::AlignItems::Center)
        .spacing(14.0f)
    }.padding(24.0f));

    win->show();
    return app.run();
}
