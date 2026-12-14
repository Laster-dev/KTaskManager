#include <string>
import kernetile;

int main() {
    ktui::Application app;
    ktui::WindowDesc desc;
    desc.title = "KerneTile KTUI C++20 Module Demo";
    desc.size = {520.0f, 320.0f};
    auto win = app.create_window(desc);
    if (!win) return 1;

    ktui::Property<std::string> status{"一行 import kernetile; 零头文件解析开销！"};
    int clicks = 0;

    win->set_content(ktui::Box {
        ktui::VStack {
            ktui::Text("Hello, C++20 Module!")
                .font_size(22.0f)
                .font_weight(ktui::FontWeight::SemiBold),
            ktui::Text()
                .font_size(13.0f)
                .bind(&ktui::RenderText::set_text, status),
            ktui::Button("点我计数")
                .variant(ktui::ButtonVariant::Accent)
                .on_click([&]() {
                    clicks++;
                    status.set("已点击 " + std::to_string(clicks) + " 次 — import kernetile; 编译成功！");
                })
        }
        .align_items(ktui::AlignItems::Center)
        .spacing(14.0f)
    }.padding(24.0f));

    win->show();
    return app.run();
}
