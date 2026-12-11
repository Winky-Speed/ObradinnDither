#include <SFML/Graphics.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

using namespace sf;

// ranks[y][x]保存点亮的排名，thresholds[y][x]保存转换后的8位阈值
using RankMatrix = std::vector<std::vector<unsigned int>>;
using ThresholdMatrix = std::vector<std::vector<std::uint8_t>>;

constexpr unsigned int minBayerSide = 2;
constexpr unsigned int maxBayerSide = 1024;
const std::filesystem::path saveDirectory{LR"(E:\Temp\saveimg)"};
constexpr std::array imageSources{
    std::pair{"img/Hisui.jpg", "Hisui"},
    std::pair{"img/liam-appelbe-dither-test.png", "Liam Appelbe test image"}};

struct DitherPalette
{
    Color dark;
    Color light;
};

struct DitherImage
{
    Image grayscale;   // 抖动使用的灰度图，缩小显示时已经适配到窗口绘制区域
    Texture original;  // 按1显示的原图
    Texture dithered;  // 按5显示的Bayer抖动结果
    View originalView;
    View ditheredView;
};

struct InputActions
{
    unsigned int side;
    bool showOriginal;
    bool switchImage = false;
    bool saveImage = false;
};

// 函数声明
bool Init(RenderWindow &window, RenderWindow &previewWindow, Vector2u imageSize, const char *title);
Image MakeGrayscale(const Image &original);
std::optional<Image> ShrinkImage(const Texture &original, Vector2u size);
bool PrepareDitherImage(const RenderWindow &window, const Image &original, DitherImage &image);
RankMatrix GenerateBayerRanks(unsigned int side);
ThresholdMatrix GenerateBayerMatrix(unsigned int side);
void Dither_noise(const Image &grayscale, const ThresholdMatrix &thresholds,
                  const DitherPalette &palette, std::vector<std::uint8_t> &output);
bool UpdateBayerPreview(RenderWindow &window, Texture &texture, Sprite &sprite,
                        const ThresholdMatrix &thresholds);
InputActions HandleInput(RenderWindow &window, RenderWindow &previewWindow, unsigned int side, bool showOriginal);
bool SwitchToNextImage(RenderWindow &window, DitherImage &image, std::size_t &imageIndex,
                       Sprite &original, Sprite &dithered);
std::optional<Image> CaptureWindow(RenderWindow &window);
void SaveImage(const Image &frame, const char *sourcePath, unsigned int side, bool showOriginal);
bool Mainloop(RenderWindow &window, RenderWindow &previewWindow, DitherImage &image,
              const DitherPalette &palette);

// 准备配色和第一张测试图，创建两个窗口后进入主循环
int main()
{
    const DitherPalette palette{Color(51, 51, 25), Color(229, 255, 255)};
    Image original;
    const auto &[path, title] = imageSources.front();
    if (!original.loadFromFile(path))
        return 1;

    RenderWindow window;
    RenderWindow previewWindow;
    if (!Init(window, previewWindow, original.getSize(), title))
        return 1;

    DitherImage image;
    if (!PrepareDitherImage(window, original, image))
        return 1;

    return Mainloop(window, previewWindow, image, palette) ? 0 : 1;
}

// 函数实现

// 根据首张图和桌面尺寸创建主窗口，并为右侧的矩阵预览留出空间
bool Init(RenderWindow &window, RenderWindow &previewWindow, Vector2u imageSize, const char *title)
{
    const auto desktop = VideoMode::getDesktopMode().size;
    const unsigned int previewSide = std::max(1u, std::min(320u, desktop.x / 4));
    const float availableWidth = std::max(1.f, desktop.x * 0.9f - previewSide);
    // 宽和高各算一个能容纳首张图的倍率，取较小的一个，1.f把初始窗口限制在原图尺寸以内
    // 这里算的是窗口大小。之后切图时，PrepareDitherImage会在这个窗口内重新安排图片的显示区域
    const float scale = std::min({1.f, availableWidth / imageSize.x, desktop.y * 0.85f / imageSize.y});
    const Vector2u windowSize{
        std::max(1u, static_cast<unsigned int>(imageSize.x * scale)),
        std::max(1u, static_cast<unsigned int>(imageSize.y * scale))};

    window.create(VideoMode(windowSize), title, Style::Titlebar | Style::Close);
    window.setFramerateLimit(60);
    previewWindow.create(VideoMode({previewSide, previewSide}), "Bayer", Style::Titlebar | Style::Close);
    window.setPosition({24, 64});
    previewWindow.setPosition({48 + static_cast<int>(windowSize.x), 64});
    return window.isOpen() && previewWindow.isOpen();
}

// 复制原图的RGBA像素，按0.299R + 0.587G + 0.114B计算灰度并保留Alpha
Image MakeGrayscale(const Image &original)
{
    const auto size = original.getSize();
    const auto *source = original.getPixelsPtr();
    const auto length = std::size_t(size.x) * size.y * 4;
    std::vector<std::uint8_t> pixels(source, source + length);
    for (std::size_t i = 0; i < length; i += 4)
    {
        // 权重乘以1000，加500后做整数除法，相当于四舍五入
        const auto gray = static_cast<std::uint8_t>(
            (299u * pixels[i] + 587u * pixels[i + 1] + 114u * pixels[i + 2] + 500u) / 1000u);
        pixels[i] = pixels[i + 1] = pixels[i + 2] = gray;
    }
    return Image(size, pixels.data());
}

// RenderTexture可以像窗口一样draw，但画出来的像素存进纹理
// size是缩小后的显示尺寸。调用者已给原图打开双线性插值，SFML会用相邻像素混合出目标颜色
std::optional<Image> ShrinkImage(const Texture &original, Vector2u size)
{
    RenderTexture resized;
    if (!resized.resize(size))
    {
        std::cerr << "无法创建缩小图像的纹理\n";
        return std::nullopt;
    }
    // View覆盖完整的原图坐标范围，SFML把这个范围映射到较小的离屏纹理上
    resized.setView(View(FloatRect({0.f, 0.f}, Vector2f(original.getSize()))));
    resized.clear(Color::Transparent);
    resized.draw(Sprite(original), RenderStates(BlendNone));
    resized.display();
    return resized.getTexture().copyToImage();
}

// 启动或切图时计算显示区域，并准备抖动使用的灰度图
// 原图与抖动图共用一个居中的viewport，两种View分别使用自己的纹理坐标
bool PrepareDitherImage(const RenderWindow &window, const Image &original, DitherImage &image)
{
    DitherImage next;
    if (!next.original.loadFromImage(original))
        return false;

    const Vector2f imageSize(original.getSize());
    const Vector2f windowSize(window.getSize());
    // 窗口的宽、高分别除以原图的宽、高，取较小的倍率，整张图就能等比放进窗口
    // 例如2560×1440的Hisui放进1984×1116的窗口，宽和高都缩到原来的0.775倍
    const float scale = std::min(windowSize.x / imageSize.x, windowSize.y / imageSize.y);
    // viewport使用0到1的相对坐标。图片占多少就填多少，剩余空间在两边平分
    // 各方向至少留一个窗口像素，避免绘制区域宽或高为0
    const Vector2f viewportSize{
        std::clamp(imageSize.x * scale / windowSize.x, 1.f / windowSize.x, 1.f),
        std::clamp(imageSize.y * scale / windowSize.y, 1.f / windowSize.y, 1.f)};
    const Vector2f viewportPosition = (Vector2f{1.f, 1.f} - viewportSize) / 2.f;
    const FloatRect viewport(viewportPosition, viewportSize);
    next.originalView = View(FloatRect({0.f, 0.f}, imageSize));
    next.originalView.setViewport(viewport);
    // setSmooth(true)让SFML混合相邻像素的颜色，原图缩小显示和ShrinkImage都用这一设置
    next.original.setSmooth(scale < 1.f);

    // 需要缩小时，先缩小原图再抖动。若先排好亮暗点，最近邻缩小会跳过一些点，容易形成粗条纹
    if (scale < 1.f)
    {
        // getViewport把相对坐标换算成窗口上的整数像素范围，用它来确定缩小后的图像宽高
        const Vector2u displaySize(window.getViewport(next.originalView).size);
        const auto resized = ShrinkImage(next.original, displaySize);
        if (!resized)
            return false;
        next.grayscale = MakeGrayscale(*resized);
    }
    else
        // 倍率大于或等于1时，保留原图的像素网格做抖动。港湾图的网点会在绘制时一起放大
        next.grayscale = MakeGrayscale(original);

    // 缩小分支的输出纹理与绘制区域等大，网点按窗口像素一对一显示
    // 放大分支的输出纹理与原图等大，默认最近邻会复制已有网点，保留亮色和暗色
    const auto ditherSize = next.grayscale.getSize();
    if (!next.dithered.resize(ditherSize))
        return false;
    next.ditheredView = View(FloatRect({0.f, 0.f}, Vector2f(ditherSize)));
    next.ditheredView.setViewport(viewport);
    image = std::move(next);
    return true;
}

// 递归生成排名矩阵，side取2的幂
// 每个旧排名乘4，四个象限分别加0、2、3、1，点亮时先走一条对角线再走另一条
RankMatrix GenerateBayerRanks(unsigned int side)
{
    if (side == 0 || (side & (side - 1)) != 0)
        throw std::invalid_argument("Bayer matrix side must be a power of two");
    if (side == 1)
        return {{0}};

    const unsigned int half = side / 2;
    const RankMatrix smaller = GenerateBayerRanks(half);
    RankMatrix ranks(side, std::vector<unsigned int>(side));
    for (unsigned int y = 0; y < half; ++y)
    {
        for (unsigned int x = 0; x < half; ++x)
        {
            const unsigned int rank = 4 * smaller[y][x];
            ranks[y][x] = rank;                   // 左上 +0
            ranks[y][x + half] = rank + 2;        // 右上 +2
            ranks[y + half][x] = rank + 3;        // 左下 +3
            ranks[y + half][x + half] = rank + 1; // 右下 +1
        }
    }
    return ranks;
}

// 取排名区间的中点，把0到side*side-1的排名量化成0到255的阈值
// 例如4×4的矩阵共有16个阈值，按排名顺序是8、24、…、248
ThresholdMatrix GenerateBayerMatrix(unsigned int side)
{
    const RankMatrix ranks = GenerateBayerRanks(side);
    const unsigned int cellCount = side * side;
    ThresholdMatrix thresholds(side, std::vector<std::uint8_t>(side));
    for (unsigned int y = 0; y < side; ++y)
        for (unsigned int x = 0; x < side; ++x)
            thresholds[y][x] = static_cast<std::uint8_t>((256 * ranks[y][x] + 128) / cellCount);

    return thresholds;
}

// 用输入灰度图的x、y坐标对矩阵边长取模，循环平铺Bayer阈值
// 缩小显示时查的是缩小后的像素坐标，放大显示时查的是原图像素坐标
// 灰度大于阈值时选亮色，否则选暗色，结果直接写入RGBA缓冲区
void Dither_noise(const Image &grayscale, const ThresholdMatrix &thresholds,
                  const DitherPalette &palette, std::vector<std::uint8_t> &output)
{
    const auto [width, height] = grayscale.getSize();
    const std::size_t side = thresholds.size();
    const auto *pixels = grayscale.getPixelsPtr();
    output.resize(std::size_t(width) * height * 4);

    std::size_t index = 0;
    for (unsigned int y = 0; y < height; ++y)
    {
        const auto &row = thresholds[y % side];
        for (unsigned int x = 0; x < width; ++x)
        {
            const Color &color = pixels[index] > row[x % side] ? palette.light : palette.dark;
            output[index] = color.r;
            output[index + 1] = color.g;
            output[index + 2] = color.b;
            output[index + 3] = pixels[index + 3];
            index += 4;
        }
    }
}

// 把Bayer阈值作为灰度画到右侧窗口，使用最近邻放大，方便分辨每个格子
bool UpdateBayerPreview(RenderWindow &window, Texture &texture, Sprite &sprite,
                        const ThresholdMatrix &thresholds)
{
    const auto side = static_cast<unsigned int>(thresholds.size());
    Image preview({side, side});
    for (unsigned int y = 0; y < side; ++y)
        for (unsigned int x = 0; x < side; ++x)
        {
            const auto gray = thresholds[y][x];
            preview.setPixel({x, y}, Color(gray, gray, gray));
        }

    if (!texture.loadFromImage(preview))
        return false;

    sprite.setTexture(texture, true);
    window.setView(View(FloatRect({0.f, 0.f}, Vector2f(preview.getSize()))));
    const auto sizeText = std::to_string(side);
    window.setTitle("Bayer " + sizeText + "x" + sizeText);
    return true;
}

// 两个窗口共用按键。Q在松开时请求切图，Alt+S请求保存左侧画面
InputActions HandleInput(RenderWindow &window, RenderWindow &previewWindow, unsigned int side, bool showOriginal)
{
    InputActions actions{side, showOriginal};
    for (auto *currentWindow : {&window, &previewWindow})
    {
        while (const auto event = currentWindow->pollEvent())
        {
            if (event->is<Event::Closed>())
            {
                currentWindow->close();
                break;
            }
            if (const auto *released = event->getIf<Event::KeyReleased>();
                released && released->scancode == Keyboard::Scancode::Q)
                actions.switchImage = true;

            const auto *key = event->getIf<Event::KeyPressed>();
            if (!key)
                continue;

            switch (key->scancode)
            {
            case Keyboard::Scancode::Num1:
                actions.showOriginal = true;
                break;
            case Keyboard::Scancode::Num5:
                actions.showOriginal = false;
                break;
            case Keyboard::Scancode::S:
                if (key->alt)
                    actions.saveImage = true;
                break;
            case Keyboard::Scancode::LBracket:
                actions.side = std::max(minBayerSide, actions.side / 2);
                break;
            case Keyboard::Scancode::RBracket:
                actions.side = std::min(maxBayerSide, actions.side * 2);
                break;
            default:
                break;
            }
        }
    }
    return actions;
}

// 按列表顺序循环加载测试图，成功后重新绑定纹理并适配新图的宽高比
bool SwitchToNextImage(RenderWindow &window, DitherImage &image, std::size_t &imageIndex,
                       Sprite &original, Sprite &dithered)
{
    const auto nextIndex = (imageIndex + 1) % imageSources.size();
    const auto &[path, title] = imageSources[nextIndex];
    Image next;
    if (!next.loadFromFile(path) || !PrepareDitherImage(window, next, image))
        return false;

    imageIndex = nextIndex;
    original.setTexture(image.original, true);
    dithered.setTexture(image.dithered, true);
    window.setTitle(title);
    return true;
}

// 在draw之后、display之前抓取窗口的绘制区，保存的是显示比例下的像素
// 这样原图、抖动点和两侧留边都会按窗口里看到的样子保存
std::optional<Image> CaptureWindow(RenderWindow &window)
{
    Texture snapshot;
    if (!snapshot.resize(window.getSize()))
    {
        std::cerr << "无法创建截图纹理\n";
        return std::nullopt;
    }
    snapshot.update(window);
    return snapshot.copyToImage();
}

// 用图片名和显示模式生成PNG文件名。出现重名时在文件名后加编号
// 保存目录不存在时先创建目录，失败时在控制台输出原因
void SaveImage(const Image &frame, const char *sourcePath, unsigned int side, bool showOriginal)
{
    std::error_code error;
    std::filesystem::create_directories(saveDirectory, error);
    if (error)
    {
        std::cerr << "无法创建目录 " << saveDirectory.u8string() << " (" << error.message() << ")\n";
        return;
    }

    const auto imageName = std::filesystem::path(sourcePath).stem().wstring();
    const auto sideText = std::to_wstring(side);
    const auto baseName = imageName + (showOriginal ? L"-original" : L"-bayer-" + sideText + L"x" + sideText);
    auto path = saveDirectory / (baseName + L".png");
    for (unsigned int number = 2; std::filesystem::exists(path, error); ++number)
        path = saveDirectory / (baseName + L"-" + std::to_wstring(number) + L".png");

    if (error)
    {
        std::cerr << "无法检查文件名 " << path.u8string() << " (" << error.message() << ")\n";
        return;
    }
    if (frame.saveToFile(path))
        std::cout << "已保存 " << path.u8string() << '\n';
    else
        std::cerr << "保存失败 " << path.u8string() << '\n';
}

// 处理输入、按需计算抖动，再绘制两个窗口。只在边长变化时重建阈值矩阵
bool Mainloop(RenderWindow &window, RenderWindow &previewWindow, DitherImage &image,
              const DitherPalette &palette)
{
    std::cout << "Q 切换测试图 | 1 原图，5 Bayer抖动 | [ ] 调整矩阵尺寸 | Alt+S 保存到 "
              << saveDirectory.u8string() << '\n';
    Texture thresholdTexture;
    Sprite thresholdSprite(thresholdTexture);
    Sprite original(image.original);
    Sprite dithered(image.dithered);

    unsigned int side = 4;
    bool showOriginal = false;
    bool ditherNeedsUpdate = true;
    std::size_t imageIndex = 0;
    ThresholdMatrix thresholds;
    std::vector<std::uint8_t> output;

    while (window.isOpen() && previewWindow.isOpen())
    {
        const auto actions = HandleInput(window, previewWindow, side, showOriginal);
        if (!window.isOpen() || !previewWindow.isOpen())
            break;

        side = actions.side;
        showOriginal = actions.showOriginal;
        if (actions.switchImage && SwitchToNextImage(window, image, imageIndex, original, dithered))
            ditherNeedsUpdate = true;

        if (thresholds.size() != side)
        {
            thresholds = GenerateBayerMatrix(side);
            if (!UpdateBayerPreview(previewWindow, thresholdTexture, thresholdSprite, thresholds))
                return false;
            ditherNeedsUpdate = true;
        }

        if (!showOriginal && ditherNeedsUpdate)
        {
            Dither_noise(image.grayscale, thresholds, palette, output);
            image.dithered.update(output.data());
            ditherNeedsUpdate = false;
        }

        window.clear();
        // setView设置后续draw使用的坐标映射，根据当前显示模式选对应的View
        window.setView(showOriginal ? image.originalView : image.ditheredView);
        window.draw(showOriginal ? original : dithered);
        const auto capturedFrame = actions.saveImage ? CaptureWindow(window) : std::nullopt;
        window.display();

        previewWindow.clear();
        previewWindow.draw(thresholdSprite);
        previewWindow.display();

        if (capturedFrame)
            SaveImage(*capturedFrame, imageSources[imageIndex].first, side, showOriginal);
    }
    return true;
}
