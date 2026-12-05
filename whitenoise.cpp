#include <SFML/Graphics.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>
#include <vector>

using namespace sf;

// 白噪声用二维数组存，noise[y][x]是第y行第x列的灰度值
using NoiseMatrix = std::vector<std::vector<std::uint8_t>>;

// 保存噪声方块的尺寸和它铺到原图上时的缩放、平移参数
// 抖动结果与噪声预览共用这份参数，两个窗口会采样同一套阈值
// offset.x和offset.y以原图像素为单位，正值分别向右和向下移动
struct NoiseSettings
{
    unsigned int side = 128; // 每边的噪声格数，默认生成128×128的方块
    float scale = 1.f;       // 每个噪声格在原图上占的宽度，2表示占2×2个原图像素
    Vector2i offset{};       // 默认是(0, 0)，让噪声方块从原图左上角开始平铺
};

// 抖动调色盘
struct DitherPalette
{
    Color dark;
    Color light;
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

// 创建主窗口window和噪声预览窗口noiseWindow，并把预览窗口放到主窗口右侧
// 按桌面和图片尺寸设置窗口大小，主窗口的View沿用原图的像素坐标
// 把image上传到originalTexture，后面由Mainloop用这张纹理显示原图
// 原图纹理加载成功返回true，失败时输出错误提示并返回false
bool Init(RenderWindow &window, RenderWindow &noiseWindow, const Image &image, Texture &originalTexture)
{
    const auto [width, height] = image.getSize();
    const auto [desktopWidth, desktopHeight] = VideoMode::getDesktopMode().size;
    // 噪声窗口用正方形显示，窗口大小和噪声矩阵的边长分开设置
    const unsigned int noiseWindowSide = std::max(1u, std::min(360u, desktopWidth / 4));

    // 给右边的噪声窗口留出位置，再按屏幕宽高计算原图的显示比例
    const float availableWidth = std::max(1.f, desktopWidth * 0.9f - noiseWindowSide);
    const float scale = std::min({1.f, availableWidth / width, desktopHeight * 0.85f / height});
    const Vector2u windowSize{
        std::max(1u, static_cast<unsigned int>(width * scale)),
        std::max(1u, static_cast<unsigned int>(height * scale))};
    window.create(VideoMode(windowSize), "Hisui", Style::Titlebar | Style::Close);
    window.setFramerateLimit(60);

    // View沿用原图的坐标范围，SFML负责把它缩放到窗口大小
    const Vector2f imageSize{static_cast<float>(width), static_cast<float>(height)};
    window.setView(View(FloatRect({0.f, 0.f}, imageSize)));

    // 将Image上传到Texture，后面用Sprite画到窗口上
    if (!originalTexture.loadFromImage(image))
    {
        std::cerr << "创建图片纹理失败\n";
        return false;
    }
    originalTexture.setSmooth(scale < 1.f);

    noiseWindow.create(VideoMode({noiseWindowSide, noiseWindowSide}), "Noise",
                       Style::Titlebar | Style::Close);
    // 把噪声窗口放在主窗口右侧，方便对照
    const Vector2i windowPosition{24, 64};
    window.setPosition(windowPosition);
    noiseWindow.setPosition({windowPosition.x + static_cast<int>(window.getSize().x) + 24,
                             windowPosition.y});

    return true;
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

// 为横轴或纵轴预先建立查找表，coordinates[i]是原图位置i对应的噪声下标
// length是原图这一轴的长度，side是噪声方块的边长
// scale表示一个噪声格占几个原图像素，offset是以原图像素为单位的平移量
// 用取模实现重复平铺，让缩放和平移后的格号都落回0到side-1
std::vector<unsigned int> MapNoiseAxis(unsigned int length, unsigned int side, float scale, int offset)
{
    std::vector<unsigned int> coordinates(length);

    // 直接平铺时，原图坐标对噪声边长取模即可
    if (scale == 1.f && offset == 0)
    {
        for (unsigned int pixel = 0; pixel < length; ++pixel)
            coordinates[pixel] = pixel % side;

        return coordinates;
    }

    for (unsigned int pixel = 0; pixel < length; ++pixel)
    {
        // pixel是无符号整数，先转成double，减去offset后就能保留负数
        // 噪声往右移时，左边的原图像素可能落到噪声第0格的左边
        const double shiftedPixel = static_cast<double>(pixel) - offset;

        // scale表示一个噪声格占几个原图像素，反查时要除以scale再向下取整
        // 比如offset=0、scale=2时，原图坐标0和1都会查到噪声的第0格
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
// 比较原图灰度与噪声阈值，从palette中选择亮色或暗色，保留原图的Alpha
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
            // 用噪声图上的灰度做阈值，原图灰度大于阈值时选亮色，否则选暗色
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
// 从原图左上角开始，使用和抖动相同的坐标映射和噪声矩阵
// 返回的Image中，每个像素的灰度就是该位置参与抖动比较的阈值
Image MakeNoisePreview(const NoiseMatrix &noise, const NoiseSettings &settings)
{
    // 显示原图左上角一块同样大小的区域，使用与抖动相同的阈值坐标。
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

// 处理两个窗口的按键和关闭事件，逐帧绘制，主窗口可以在原图和抖动结果间切换
// originalTexture供原图显示使用，grayscale和palette用于生成抖动结果
// 首次生成噪声和抖动结果，之后在噪声或映射参数变化时重算并更新预览标题
// 任一窗口关闭时结束循环，正常结束返回true，纹理创建失败时返回false
bool Mainloop(RenderWindow &window, RenderWindow &noiseWindow, const Texture &originalTexture,
              const Image &grayscale, const DitherPalette &palette)
{
    std::cout << "1 原图，3 抖动 | +/- 缩放 | 方向键平移 | [ ] 噪声尺寸\n"
                 "R 换随机噪声 | Home 重置缩放和平移\n";

    // 抖动结果的尺寸始终和原图一样，纹理只在这里分配一次
    Texture ditherTexture;
    if (!ditherTexture.resize(grayscale.getSize()))
    {
        std::cerr << "创建抖动结果纹理失败\n";
        return false;
    }

    // 分别创建用于显示原图、噪声预览和抖动结果的Sprite
    Texture noiseTexture;
    const Sprite original(originalTexture);
    Sprite noiseSprite(noiseTexture);
    const Sprite ditherSprite(ditherTexture);
    std::vector<std::uint8_t> output;

    NoiseSettings settings;
    // random_device提供种子，mt19937之后就从同一个序列继续取随机数
    std::mt19937 generator(std::random_device{}());
    NoiseMatrix noise;
    bool showOriginal = false; // 默认在主窗口显示抖动结果

    while (window.isOpen() && noiseWindow.isOpen())
    {
        // 先记录这一帧开始时的参数，处理完按键后再一起判断有没有变化
        const auto previous = settings;
        bool regenerate = false;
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

                const auto *key = event->getIf<Event::KeyPressed>();
                if (!key)
                    continue;

                switch (key->scancode)
                {
                case Keyboard::Scancode::Num1:
                    showOriginal = true;
                    break;
                case Keyboard::Scancode::Num3:
                    showOriginal = false;
                    break;
                // 主键盘和小键盘的加减键都可以缩放
                case Keyboard::Scancode::Equal:
                case Keyboard::Scancode::NumpadPlus:
                    settings.scale = std::min(16.f, settings.scale * 1.25f);
                    break;
                case Keyboard::Scancode::Hyphen:
                case Keyboard::Scancode::NumpadMinus:
                    settings.scale = std::max(0.25f, settings.scale / 1.25f);
                    break;
                // 方向键每次平移8个原图像素
                case Keyboard::Scancode::Left:
                    settings.offset.x -= 8;
                    break;
                case Keyboard::Scancode::Right:
                    settings.offset.x += 8;
                    break;
                case Keyboard::Scancode::Up:
                    settings.offset.y -= 8;
                    break;
                case Keyboard::Scancode::Down:
                    settings.offset.y += 8;
                    break;
                case Keyboard::Scancode::LBracket:
                    settings.side = std::max(16u, settings.side / 2);
                    break;
                case Keyboard::Scancode::RBracket:
                    settings.side = std::min(1024u, settings.side * 2);
                    break;
                case Keyboard::Scancode::R:
                    regenerate = true;
                    break; // 用同一个生成器重新抽取一张噪声图
                case Keyboard::Scancode::Home:
                    settings.scale = 1.f;
                    settings.offset = {};
                    break;
                default:
                    break;
                }
            }
        }

        if (!window.isOpen() || !noiseWindow.isOpen())
            break;

        // 第一次进来时矩阵为空，也会走到这里生成噪声
        const bool sizeChanged = noise.size() != settings.side;
        if (sizeChanged || regenerate)
            noise = GenerateWhiteNoise(settings.side, generator);

        if (sizeChanged)
        {
            if (!noiseTexture.resize({settings.side, settings.side}))
            {
                std::cerr << "创建噪声预览纹理失败\n";
                return false;
            }
            // Texture大小变了，要让Sprite重新取整张纹理的范围
            noiseSprite.setTexture(noiseTexture, true);
            const auto side = static_cast<float>(settings.side);
            noiseWindow.setView(View(FloatRect({0.f, 0.f}, {side, side})));
        }

        // 只有噪声或映射变了才逐像素计算，其他帧直接画上次的纹理
        if (sizeChanged || regenerate || settings.scale != previous.scale || settings.offset != previous.offset)
        {
            Dither_whitenoise(grayscale, noise, settings, palette, output);
            ditherTexture.update(output.data());
            noiseTexture.update(MakeNoisePreview(noise, settings));

            // 把当前参数写到噪声窗口标题，调试时可以直接看数值
            std::ostringstream title;
            title << "Noise " << settings.side << 'x' << settings.side
                  << " | " << std::fixed << std::setprecision(2) << settings.scale << "x"
                  << " | offset " << settings.offset.x << ", " << settings.offset.y;
            noiseWindow.setTitle(title.str());
        }

        // 主窗口画原图或抖动结果，右边窗口画实际使用的阈值
        window.clear();
        window.draw(showOriginal ? original : ditherSprite);
        window.display();

        noiseWindow.clear();
        noiseWindow.draw(noiseSprite);
        noiseWindow.display();
    }

    return true;
}

// 程序入口，这里设置原图路径和抖动结果使用的亮色、暗色
// 先读图并生成灰度图，再用Init初始化两个窗口，最后进入Mainloop
// 正常退出返回0，读图、初始化或主循环失败时返回1
int main()
{
    constexpr char imagePath[] = "img/Hisui.jpg";

    // 抖动结果的Macintosh配色，换配色时改这两组RGB
    const DitherPalette palette{
        Color(51, 51, 25),   // 暗色 #333319
        Color(229, 255, 255) // 亮色 #E5FFFF
    };

    Image image;
    if (!LoadImg(imagePath, image))
        return 1;
    const Image grayscale = MakeGrayscale(image);

    RenderWindow window;
    RenderWindow noiseWindow;
    Texture originalTexture;
    if (!Init(window, noiseWindow, image, originalTexture))
        return 1;

    return Mainloop(window, noiseWindow, originalTexture, grayscale, palette) ? 0 : 1;
}
