#include <SFML/Graphics.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <optional>
#include <random>
#include <sstream>
#include <utility>
#include <vector>

using namespace sf;

// 白噪声用二维数组存，noise[y][x]是第y行第x列的灰度值
using NoiseMatrix = std::vector<std::vector<std::uint8_t>>;

// 保存噪声方块的尺寸，以及它铺到抖动输入图像上时的缩放、平移参数
// 抖动结果与噪声预览共用这份参数，两个窗口会采样同一套阈值
// 缩放和平移都以参与抖动的像素为单位。缩小显示时，一个抖动像素对应一个窗口像素
// offset.x和offset.y的正值分别向右和向下移动
struct NoiseSettings
{
    unsigned int side = 128; // 每边的噪声格数，默认生成128×128的方块
    float scale = 1.f;       // 每个噪声格占的宽度，2表示占2×2个抖动输入像素
    Vector2i offset{};       // 默认是(0, 0)，让噪声方块从抖动输入图像的左上角开始平铺
};

// 抖动调色盘
struct DitherPalette
{
    Color dark;
    Color light;
};

// 每张测试图在列表里保存文件路径和显示时的窗口标题
struct ImageSource
{
    const char *path;  // 相对于程序的运行目录，Code Runner运行时会切到源码所在目录
    const char *title; // 切换到这张图后显示在主窗口的标题栏
};

// 下标0是启动时加载的图片，之后每次按Q就按列表顺序循环换图
constexpr std::array imageSources{
    ImageSource{"img/Hisui.jpg", "Hisui"},
    ImageSource{"img/liam-appelbe-dither-test.png", "Liam Appelbe test image"}
};

// 当前测试图的灰度图、两张纹理，以及绘制它们时使用的View
struct DitherImage
{
    Image grayscale;         // CPU上的灰度图，用来逐像素和噪声阈值比较
    Texture originalTexture; // 按1时显示的原图
    Texture ditherTexture;   // 与参与抖动的灰度图尺寸一致
    View originalView;
    View ditherView;
};

// 从imagePath读取原图，把读到的像素存进image，供后面显示原图和计算灰度使用
// 读取成功返回true，失败时在控制台输出文件路径并返回false
bool LoadImg(const char *imagePath, Image &image)
{
    if (!image.loadFromFile(imagePath))
    {
        std::cerr << "读取图片失败：" << imagePath << '\n';
        return false;
    }

    return true;
}

// 根据第一张图和桌面大小创建两个窗口，并把噪声预览放在主窗口右侧
// imageSize是第一张图的宽高，title是主窗口初始标题
// 这里确定两个窗口的尺寸和摆放，换图时由PrepareDitherImage调整主窗口里的绘制区域
// 两个窗口都成功打开时返回true
bool Init(RenderWindow &window, RenderWindow &noiseWindow, Vector2u imageSize, const char *title)
{
    const auto [width, height] = imageSize;
    const auto [desktopWidth, desktopHeight] = VideoMode::getDesktopMode().size;
    // 噪声窗口用正方形显示，窗口大小和噪声矩阵的边长分开设置
    const unsigned int noiseWindowSide = std::max(1u, std::min(360u, desktopWidth / 4));

    // 给右边的噪声窗口留出位置，再按屏幕宽高计算原图的显示比例
    const float availableWidth = std::max(1.f, desktopWidth * 0.9f - noiseWindowSide);
    const float scale = std::min({1.f, availableWidth / width, desktopHeight * 0.85f / height});
    const Vector2u windowSize{
        std::max(1u, static_cast<unsigned int>(width * scale)),
        std::max(1u, static_cast<unsigned int>(height * scale))};
    window.create(VideoMode(windowSize), title, Style::Titlebar | Style::Close);
    window.setFramerateLimit(60);

    noiseWindow.create(VideoMode({noiseWindowSide, noiseWindowSide}), "Noise",
                       Style::Titlebar | Style::Close);
    // 把噪声窗口放在主窗口右侧，方便对照
    const Vector2i windowPosition{24, 64};
    window.setPosition(windowPosition);
    noiseWindow.setPosition({windowPosition.x + static_cast<int>(window.getSize().x) + 24,
                             windowPosition.y});

    return window.isOpen() && noiseWindow.isOpen();
}

// 把彩色原图image转成一张同尺寸的灰度图，原图供主窗口切换显示时使用
// 在RGBA像素副本上计算灰度，让RGB三个通道都等于灰度值，保留原来的Alpha
// 返回一张新的Image，之后每次调噪声参数都可以复用这张灰度图
Image MakeGrayscale(const Image &image)
{
    const auto [width, height] = image.getSize();
    const auto *source = image.getPixelsPtr();

    // 每个像素按R、G、B、A四个字节存储，整张图一共有width * height * 4个字节
    // vector的两个参数是复制的起点和终点，复制范围为[source, source + 字节数)
    // 终点指向最后一个字节的下一位，这个地址上的数据不参与复制
    // image_copy是原图的RGBA像素副本，接下来在这份副本上计算灰度
    std::vector<std::uint8_t> image_copy(source, source + std::size_t(width) * height * 4);

    // i指向当前像素的R，每次跳过一整组RGBA
    for (std::size_t i = 0; i < image_copy.size(); i += 4)
    {
        // 平均法用gray = (R + G + B) / 3，三个通道的权重相同
        // 加权法用gray = 0.299 * R + 0.587 * G + 0.114 * B，绿色分量权重最大
        // 这里用加权法，把权重乘以1000转成整数，除以1000前加500用来四舍五入
        const auto gray = static_cast<std::uint8_t>(
            (299u * image_copy[i] + 587u * image_copy[i + 1] + 114u * image_copy[i + 2] + 500u) / 1000u);
        image_copy[i] = image_copy[i + 1] = image_copy[i + 2] = gray; // 只修改RGB，保留Alpha
    }

    // Image的第一个参数给宽高，第二个参数给RGBA数组的首地址
    // SFML会把数组里的像素复制到新Image里，新图有自己的像素数据
    return Image(image.getSize(), image_copy.data());
}

// RenderTexture可以像窗口一样draw，但绘制出的像素存进纹理
// 数字图像处理实验四里，曾把原图像素乘以scale直接写到放大后的图上
// 放大两倍时，原图位置0、1、2分别写到了0、2、4，中间的1和3就空出来了
// 可以反过来遍历目标像素，从目标位置除以scale取回原图坐标
// 这里由SFML完成坐标映射和双线性插值，得到缩小后的像素，再读回Image供抖动使用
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

// 启动或切图时计算居中的显示区域，准备抖动使用的灰度图
// current是正在显示的图片，先准备好新的纹理和View，成功后再一起替换
bool PrepareDitherImage(const RenderWindow &window, const Image &original, DitherImage &current)
{
    DitherImage staged;
    if (!staged.originalTexture.loadFromImage(original))
    {
        std::cerr << "准备原图纹理失败\n";
        return false;
    }

    const Vector2f windowSize(window.getSize());
    const Vector2f imageSize(original.getSize());
    // 宽和高各算一个能放进窗口的比例，取较小的那个，图片就能等比显示
    // 这个scale管整张图的显示尺寸，NoiseSettings.scale管参与抖动的像素怎样查噪声格
    const float scale = std::min(windowSize.x / imageSize.x, windowSize.y / imageSize.y);
    // viewport使用0到1的相对坐标，显示区域外的空白在两边平分
    const Vector2f viewportSize{
        std::clamp(imageSize.x * scale / windowSize.x, 1.f / windowSize.x, 1.f),
        std::clamp(imageSize.y * scale / windowSize.y, 1.f / windowSize.y, 1.f)};
    const Vector2f viewportPosition = (Vector2f{1.f, 1.f} - viewportSize) / 2.f;
    const FloatRect viewport(viewportPosition, viewportSize);
    staged.originalView = View(FloatRect({0.f, 0.f}, imageSize));
    staged.originalView.setViewport(viewport);

    // setSmooth(true)让SFML混合相邻像素的颜色，原图缩小显示和ShrinkImage都用这一设置
    staged.originalTexture.setSmooth(scale < 1.f);
    if (scale < 1.f)
    {
        // 先缩到viewport实际占用的整数像素尺寸，再转灰度并抖动
        // 生成的亮暗点最后按一个纹理像素对应一个窗口像素来显示，避免缩小时跳过网点
        const Vector2u displaySize(window.getViewport(staged.originalView).size);
        const auto resized = ShrinkImage(staged.originalTexture, displaySize);
        if (!resized)
            return false;
        staged.grayscale = MakeGrayscale(*resized);
    }
    else
        // 原尺寸或放大显示时，按原图尺寸抖动，画到窗口时用最近邻放大已有的亮暗点
        staged.grayscale = MakeGrayscale(original);

    // 两张纹理共用同一个窗口绘制区域，各自用自己的像素尺寸建立View
    const auto ditherSize = staged.grayscale.getSize();
    if (!staged.ditherTexture.resize(ditherSize))
    {
        std::cerr << "准备抖动纹理失败\n";
        return false;
    }
    staged.ditherView = View(FloatRect({0.f, 0.f}, Vector2f(ditherSize)));
    staged.ditherView.setViewport(viewport);
    current = std::move(staged);
    return true;
}

// 生成side行、side列的白噪声矩阵，noise[y][x]是第y行第x列的阈值
// 每格都用generator均匀抽取一个0到255的整数
// generator按引用传入，重新生成矩阵时从同一个随机数序列继续取值
NoiseMatrix GenerateWhiteNoise(unsigned int side, std::mt19937 &generator)
{
    std::uniform_int_distribution<int> randomGray(0, 255);
    NoiseMatrix noise(side, std::vector<std::uint8_t>(side));

    for (auto &row : noise)
        for (auto &value : row)
            value = static_cast<std::uint8_t>(randomGray(generator));

    return noise;
}

// 为横轴或纵轴预先建立查找表，coordinates[i]是抖动输入图像中位置i对应的噪声下标
// length是抖动输入图像这一轴的长度，side是噪声方块的边长
// scale表示一个噪声格占几个抖动输入像素，offset是以这些像素为单位的平移量
// 用取模实现重复平铺，让缩放和平移后的格号都落回0到side-1
std::vector<unsigned int> MapNoiseAxis(unsigned int length, unsigned int side, float scale, int offset)
{
    std::vector<unsigned int> coordinates(length);

    // 直接平铺时，输入像素坐标对噪声边长取模即可
    if (scale == 1.f && offset == 0)
    {
        for (unsigned int pixel = 0; pixel < length; ++pixel)
            coordinates[pixel] = pixel % side;

        return coordinates;
    }

    for (unsigned int pixel = 0; pixel < length; ++pixel)
    {
        // pixel是无符号整数，先转成double，减去offset后就能保留负数
        // 噪声往右移时，左边的输入像素可能落到噪声第0格的左边
        const double shiftedPixel = static_cast<double>(pixel) - offset;

        // 跟缩放图像一样，从目标位置反查来源时要除以scale
        // 噪声阈值按格子存，用floor找到落在哪一格，再取那一格的阈值
        // 比如offset=0、scale=2时，输入坐标0和1都会查到噪声的第0格
        const auto noisePixel = static_cast<std::int64_t>(std::floor(shiftedPixel / scale));

        // 取模让噪声图重复平铺。若余数为负，加一个边长就能绕回方块内
        // 边长为3时，每一块噪声的下标0、1、2分别对应A、B、C
        // 噪声格号          -3  -2  -1 | 0  1  2 | 3
        // C++余数            0  -2  -1 | 0  1  2 | 0
        // 修正后下标         0   1   2 | 0  1  2 | 0
        // 对应噪声格         A   B   C | A  B  C | A
        // 比如scale=2、offset=1时，x=0算出格号-1，修正后取到左边上一块的C
        auto noiseIndex = noisePixel % side;
        if (noiseIndex < 0)
            noiseIndex += side;

        coordinates[pixel] = static_cast<unsigned int>(noiseIndex);
    }

    return coordinates;
}

// 用settings中的缩放和平移，把灰度图grayscale上的每个像素映射到噪声矩阵noise
// 比较输入像素的灰度与噪声阈值，从palette中选择亮色或暗色，保留像素的Alpha
// 结果按RGBA顺序写入output，调用方可以把这块像素数据直接上传到结果纹理
void Dither_whitenoise(const Image &grayscale, const NoiseMatrix &noise,
                       const NoiseSettings &settings, const DitherPalette &palette,
                       std::vector<std::uint8_t> &output)
{
    const auto [width, height] = grayscale.getSize();
    // 提前算好缩放和平移后的坐标，内层循环只需要查表
    const auto noiseX = MapNoiseAxis(width, settings.side, settings.scale, settings.offset.x);
    const auto noiseY = MapNoiseAxis(height, settings.side, settings.scale, settings.offset.y);
    const auto *pixels = grayscale.getPixelsPtr();
    output.resize(std::size_t(width) * height * 4);

    std::size_t index = 0;
    for (unsigned int y = 0; y < height; ++y)
    {
        const auto &noiseRow = noise[noiseY[y]];
        for (unsigned int x = 0; x < width; ++x)
        {
            // 用噪声图上的灰度做阈值，输入灰度大于阈值时选亮色，否则选暗色
            const std::uint8_t threshold = noiseRow[noiseX[x]];
            const Color &color = pixels[index] > threshold ? palette.light : palette.dark;
            output[index] = color.r;
            output[index + 1] = color.g;
            output[index + 2] = color.b;
            output[index + 3] = pixels[index + 3]; // 输出沿用原图的透明度
            index += 4;
        }
    }
}

// 生成噪声窗口显示的灰度图，宽高都是settings.side
// 从抖动输入图像的左上角开始，使用和抖动相同的坐标映射和噪声矩阵
// 返回的Image中，每个像素的灰度就是该位置参与抖动比较的阈值
Image MakeNoisePreview(const NoiseMatrix &noise, const NoiseSettings &settings)
{
    // 显示抖动输入图像左上角一块同样大小的区域，使用与抖动相同的阈值坐标
    const auto noiseX = MapNoiseAxis(settings.side, settings.side, settings.scale, settings.offset.x);
    const auto noiseY = MapNoiseAxis(settings.side, settings.side, settings.scale, settings.offset.y);
    // 缩放为1、平移为0时，预览刚好显示一个噪声方块
    Image preview({settings.side, settings.side});

    for (unsigned int y = 0; y < settings.side; ++y)
    {
        for (unsigned int x = 0; x < settings.side; ++x)
        {
            const auto threshold = noise[noiseY[y]][noiseX[x]];
            preview.setPixel({x, y}, Color(threshold, threshold, threshold));
        }
    }

    return preview;
}

// 记录本帧处理完按键后的噪声参数和显示模式，以及待执行的切图和重新生成请求
struct InputActions
{
    NoiseSettings settings;
    bool showOriginal = false;
    bool switchImage = false;
    bool regenerateNoise = false;
};

// 读取两个窗口的关闭和按键事件，用当前设置初始化结果，再按事件顺序修改结果中的副本
// 例如先按Home再按右方向键，会先把平移归零，再向右移动8像素
// 主循环拿到结果后应用新设置，并执行Q切图和R重新生成噪声的请求
InputActions HandleInput(RenderWindow &window, RenderWindow &noiseWindow,
                         const NoiseSettings &currentSettings, bool showOriginal)
{
    InputActions inputActions{currentSettings, showOriginal};
    // 两个窗口用同一套按键逻辑，所以焦点在哪边都可以调参数
    for (auto *currentWindow : {&window, &noiseWindow})
    {
        while (const auto event = currentWindow->pollEvent())
        {
            if (event->is<Event::Closed>())
            {
                currentWindow->close();
                break;
            }

            // 用Q的松开事件记录一次换图请求，统一在两个窗口的事件处理完后执行
            // getIf取到松开事件后，再用scancode确认松开的是Q键
            if (const auto *released = event->getIf<Event::KeyReleased>();
                released && released->scancode == Keyboard::Scancode::Q)
            {
                inputActions.switchImage = true;
                continue;
            }

            const auto *key = event->getIf<Event::KeyPressed>();
            if (!key)
                continue;

            switch (key->scancode)
            {
            case Keyboard::Scancode::Num1:
                inputActions.showOriginal = true;
                break;
            case Keyboard::Scancode::Num3:
                inputActions.showOriginal = false;
                break;
            // 主键盘和小键盘的加减键都可以缩放
            case Keyboard::Scancode::Equal:
            case Keyboard::Scancode::NumpadPlus:
                inputActions.settings.scale = std::min(16.f, inputActions.settings.scale * 1.25f);
                break;
            case Keyboard::Scancode::Hyphen:
            case Keyboard::Scancode::NumpadMinus:
                inputActions.settings.scale = std::max(0.25f, inputActions.settings.scale / 1.25f);
                break;
            // 方向键每次平移8个抖动输入像素
            case Keyboard::Scancode::Left:
                inputActions.settings.offset.x -= 8;
                break;
            case Keyboard::Scancode::Right:
                inputActions.settings.offset.x += 8;
                break;
            case Keyboard::Scancode::Up:
                inputActions.settings.offset.y -= 8;
                break;
            case Keyboard::Scancode::Down:
                inputActions.settings.offset.y += 8;
                break;
            case Keyboard::Scancode::LBracket:
                inputActions.settings.side = std::max(16u, inputActions.settings.side / 2);
                break;
            case Keyboard::Scancode::RBracket:
                inputActions.settings.side = std::min(1024u, inputActions.settings.side * 2);
                break;
            case Keyboard::Scancode::R:
                inputActions.regenerateNoise = true;
                break; // 用同一个生成器重新抽取一张噪声图
            case Keyboard::Scancode::Home:
                inputActions.settings.scale = 1.f;
                inputActions.settings.offset = {};
                break;
            default:
                break;
            }
        }
    }

    return inputActions;
}

// 按图片列表顺序加载下一张测试图，成功后更新Sprite的纹理范围、视图和标题
// 如果读取或创建纹理失败，保留当前图片和下标，返回false
bool SwitchToNextImage(RenderWindow &window, DitherImage &image, std::size_t &imageIndex,
                       Sprite &original, Sprite &ditherSprite)
{
    // 图片下标走到列表末尾后用取模回到0
    const auto nextIndex = (imageIndex + 1) % imageSources.size();
    const auto &nextSource = imageSources[nextIndex];
    Image nextImage;
    if (!LoadImg(nextSource.path, nextImage) || !PrepareDitherImage(window, nextImage, image))
        return false;

    imageIndex = nextIndex;
    // 新图尺寸可能不同，setTexture的第二个参数传true，让Sprite取新纹理的完整范围
    original.setTexture(image.originalTexture, true);
    ditherSprite.setTexture(image.ditherTexture, true);
    window.setTitle(nextSource.title);
    return true;
}

// 用当前噪声矩阵和映射参数刷新右侧预览，纹理尺寸变化时一起更新Sprite和View
// 最后更新标题栏里的边长、缩放倍数和平移量。创建纹理失败时返回false
bool UpdateNoisePreview(RenderWindow &noiseWindow, Texture &noiseTexture, Sprite &noiseSprite,
                        const NoiseMatrix &noise, const NoiseSettings &settings)
{
    const Vector2u previewSize{settings.side, settings.side};
    if (noiseTexture.getSize() != previewSize)
    {
        if (!noiseTexture.resize(previewSize))
        {
            std::cerr << "创建噪声预览纹理失败\n";
            return false;
        }

        noiseSprite.setTexture(noiseTexture, true);
        const auto side = static_cast<float>(settings.side);
        noiseWindow.setView(View(FloatRect({0.f, 0.f}, {side, side})));
    }

    noiseTexture.update(MakeNoisePreview(noise, settings));
    std::ostringstream title;
    title << "Noise " << settings.side << 'x' << settings.side
          << " | " << std::fixed << std::setprecision(2) << settings.scale << "x"
          << " | offset " << settings.offset.x << ", " << settings.offset.y;
    noiseWindow.setTitle(title.str());
    return true;
}

// 逐帧处理输入，按需要更新抖动结果和噪声预览，最后绘制两个窗口
// 任一窗口关闭时正常退出，噪声预览纹理创建失败时返回false
bool Mainloop(RenderWindow &window, RenderWindow &noiseWindow, DitherImage &image, const DitherPalette &palette)
{
    std::cout << "Q 切换测试图 | 1 原图，3 抖动 | +/- 缩放 | 方向键平移 | [ ] 噪声尺寸\n"
                 "R 换随机噪声 | Home 重置缩放和平移\n";

    Texture noiseTexture;
    Sprite original(image.originalTexture);
    Sprite noiseSprite(noiseTexture);
    Sprite ditherSprite(image.ditherTexture);
    std::vector<std::uint8_t> output;
    std::size_t imageIndex = 0; // main里先加载imageSources的第0张图

    NoiseSettings settings;
    // random_device提供种子，mt19937之后就从同一个序列继续取随机数
    std::mt19937 generator(std::random_device{}());
    NoiseMatrix noise;
    bool showOriginal = false; // 默认显示抖动结果

    while (window.isOpen() && noiseWindow.isOpen())
    {
        const auto inputActions = HandleInput(window, noiseWindow, settings, showOriginal);
        if (!window.isOpen() || !noiseWindow.isOpen())
            break;

        // 应用新设置前先比较缩放和平移，决定是否需要重新计算阈值映射
        const bool noiseMappingChanged = settings.scale != inputActions.settings.scale ||
                                         settings.offset != inputActions.settings.offset;
        settings = inputActions.settings;
        showOriginal = inputActions.showOriginal;

        const bool imageChanged =
            inputActions.switchImage && SwitchToNextImage(window, image, imageIndex, original, ditherSprite);
        const bool regenerateNoise = inputActions.regenerateNoise || noise.size() != settings.side;
        if (regenerateNoise)
            noise = GenerateWhiteNoise(settings.side, generator);

        // 单独换图时沿用当前阈值。噪声发生变化时才需要同时刷新右边的预览
        const bool noiseChanged = regenerateNoise || noiseMappingChanged;
        if (imageChanged || noiseChanged)
        {
            Dither_whitenoise(image.grayscale, noise, settings, palette, output);
            image.ditherTexture.update(output.data());
        }

        if (noiseChanged && !UpdateNoisePreview(noiseWindow, noiseTexture, noiseSprite, noise, settings))
            return false;

        window.clear();
        // 原图和抖动图的纹理尺寸可能不同，根据显示模式选择对应的View
        window.setView(showOriginal ? image.originalView : image.ditherView);
        window.draw(showOriginal ? original : ditherSprite);
        window.display();

        noiseWindow.clear();
        noiseWindow.draw(noiseSprite);
        noiseWindow.display();
    }

    return true;
}

// 程序入口，这里设置抖动结果使用的亮色、暗色
// 先读取第一张测试图，再用Init创建两个窗口，按主窗口尺寸准备纹理后进入Mainloop
// 正常退出返回0，读图、初始化或主循环失败时返回1
int main()
{
    // 抖动结果的Macintosh配色，换配色时改这两组RGB
    const DitherPalette palette{
        Color(51, 51, 25),   // 暗色 #333319
        Color(229, 255, 255) // 亮色 #E5FFFF
    };

    Image firstImage;
    const auto &firstSource = imageSources.front();
    if (!LoadImg(firstSource.path, firstImage))
        return 1;

    RenderWindow window;
    RenderWindow noiseWindow;
    if (!Init(window, noiseWindow, firstImage.getSize(), firstSource.title))
        return 1;

    DitherImage image;
    if (!PrepareDitherImage(window, firstImage, image))
        return 1;

    return Mainloop(window, noiseWindow, image, palette) ? 0 : 1;
}
