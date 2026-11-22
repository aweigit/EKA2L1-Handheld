
#include <string>

#include <state.h>
#include <thread.h>
#include <common/fileutils.h>
#include <common/path.h>
#include <drivers/audio/audio.h>
#include <drivers/camera/camera_collection.h>
#include <drivers/graphics/graphics.h>
#include <common/log.h>

#if EKA2L1_ARCH(ARM)
#include <cpu/12l1r/tests/test_entry.h>
#endif

#include <SDL2/SDL.h>
#include <SDL2/SDL_syswm.h>
#include <iostream>
#include <unistd.h>

#include <EGL/egl.h>
#include <gbm.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <fcntl.h>
#include "cJSON.h"
struct gbm_device *gbm_device;
struct gbm_surface *gbm_surface;
int g_device_fd;
drmModeConnectorPtr connector = NULL;
drmModeCrtcPtr crtc = NULL;
drmModeEncoderPtr encoder = NULL;
drmModeResPtr res = NULL;

// #define CATCH_CONFIG_RUNNER
// #define CATCH_CONFIG_ANDROID_LOGWRITE

// #include <catch2/catch.hpp>
SDL_Joystick *g_joystick=NULL;
int source_width=640,source_height=480;
int display_width=640,display_height=480;
bool capturing = true;
int rotate=0;

#define M_QUIT1 8
#define M_QUIT2 9

extern void emu_Emulator_setDirectory(//设置当前工作路径，就是设置pwd
    const char *cstr);

extern bool emu_Emulator_startNative(uint32_t rotate=0);
extern bool emu_Emulator_startNative_install(const char*rom, const char*pkg);//生成emu，入口点

extern int emu_Emulator_installApp(std::string path);
extern void emu_Emulator_surfaceChanged(void* surface,//根据android surface生成native window，并开始窗口线程
    int width, int height);
extern void emu_Emulator_launchApp(int uid);
extern void surfaceRedrawNeeded() ;
extern void emu_Emulator_pressKey(int key, int keystat);
extern void emu_Emulator_rescanDevices();

extern void emu_Emulator_getDeviceFirmwareCodes();
extern void emu_Emulator_getDevices();
extern void emu_Emulator_setScreenParams(//设置屏幕参数
    int background_color, int scale_ratio,
    int scale_type, int gravity);
extern int emu_Emulator_installDevice(std::string rpkg_path,//安装设备，参数为固件包路径(ROM文件和RPKG文件)
	std::string rom_path, bool install_rpkg);
extern void emu_Emulator_setCurrentDevice(int32_t id, bool is_temp);
extern void emu_Emulator_rotate(uint32_t rotate);

extern std::vector<std::string> getApps(std::string);
extern bool readResolutionAdvanced(const std::string& filename, int& width, int& height);

#define SDL_AXIS_TRIGGERLEFT 100
#define SDL_AXIS_TRIGGERRIGHT 101

// Shared physical-button mapping used by the launcher and all native frontends.
#include "game_launcher_keymap.h"
static game_launcher::RotationChord rotation_chord;
static game_launcher::Keymap input_keymap = game_launcher::default_keymap();
int loadConfig() {
    std::string warning;
    input_keymap = game_launcher::load_keymap("keymap.cfg", game_launcher::default_keymap(), &warning);
    const char *override_path = std::getenv(game_launcher::keymap_environment);
    if (override_path && *override_path)
        input_keymap = game_launcher::load_keymap(override_path, input_keymap, &warning);
    std::cout << "[input] Keymap: " << (override_path && *override_path ? override_path : "keymap.cfg")
              << '\n' << game_launcher::keymap_text(input_keymap) << std::flush;
    if (!warning.empty()) std::cerr << "[input] " << warning << '\n';
    return 0;
}
int joy2emu(int button) { return game_launcher::controller_key(input_keymap, button); }

short joymouseX = 0;
short joymouseY = 0;
bool use_mouse = 0;
// mouse cursor image
unsigned char joymouseImage[374] =
{
	0,0,0,0,0,1,1,0,0,0,0,0,0,0,0,0,0,
	0,0,0,0,1,2,2,1,0,0,0,0,0,0,0,0,0,
	0,0,0,0,1,2,2,1,0,0,0,0,0,0,0,0,0,
	0,0,0,0,1,2,2,1,0,0,0,0,0,0,0,0,0,
	0,0,0,0,1,2,2,1,1,1,0,0,0,0,0,0,0,
	0,0,0,0,1,2,2,1,2,2,1,1,1,0,0,0,0,
	0,0,0,0,1,2,2,1,2,2,1,2,2,1,1,0,0,
	0,0,0,0,1,2,2,1,2,2,1,2,2,1,2,1,0,
	1,1,1,0,1,2,2,1,2,2,1,2,2,1,2,2,1,
	1,2,2,1,1,2,2,2,2,2,2,2,2,1,2,2,1,
	1,2,2,2,1,2,2,2,2,2,2,2,2,2,2,2,1,
	0,1,2,2,2,2,2,2,2,2,2,2,2,2,2,2,1,
	0,0,1,2,2,2,2,2,2,2,2,2,2,2,2,2,1,
	0,0,1,2,2,2,2,2,2,2,2,2,2,2,2,2,1,
	0,0,0,1,2,2,2,2,2,2,2,2,2,2,2,2,1,
	0,0,0,1,2,2,2,2,2,2,2,2,2,2,2,1,0,
	0,0,0,0,1,2,2,2,2,2,2,2,2,2,2,1,0,
	0,0,0,0,1,2,2,2,2,2,2,2,2,2,2,1,0,
	0,0,0,0,0,1,2,2,2,2,2,2,2,2,1,0,0,
	0,0,0,0,0,1,2,2,2,2,2,2,2,2,1,0,0,
	0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,0,0
};

uint32_t frameDeadline = 0;

#define STICK_DEAD_ZONE 8000  // 死区阈值，可调
#define TRIGGER_PRESS_THRESHOLD   8000  // 按下阈值
#define TRIGGER_RELEASE_THRESHOLD 2000  // 释放阈值（必须 <= PRESS）
// 配置参数（可调整）
#define DEAD_ZONE      0.15f   // 摇杆死区（0.0 ～ 1.0）
#define SENSITIVITY    4.0f    // 每帧最大移动像素（越高越快）
#define USE_RADIAL_DZ  1       // 1 = 径向死区，0 = 轴向死区
static bool left_trigger_active  = false;
static bool right_trigger_active = false;

// 当前方向状态（避免重复打印/触发）
static bool up    = false;
static bool down  = false;
static bool left  = false;
static bool right = false;

// 存储当前轴值（用于帧更新或事件驱动）
static Sint16 left_x = 0;
static Sint16 left_y = 0;

//SDL_CONTROLLER_BUTTON_LEFTSTICK / RIGHTSTICK（按下摇杆）
//SDL_CONTROLLER_AXIS_TRIGGERLEFT / RIGHT L2、R2为扳机键，与摇杆相同，但是只有正值
//SDL_CONTROLLER_BUTTON_DPAD_UP 方向键

// 用于保存已连接的手柄
std::map<SDL_JoystickID, SDL_GameController*> g_gameControllers;

// 归一化单轴（仅用于轴向死区）
static float normalize_axis(Sint16 axis, float deadzone) {
    float val = axis / 32768.0f;
    if (fabsf(val) < deadzone) return 0.0f;
    float sign = (val > 0) ? 1.0f : -1.0f;
    return sign * ((fabsf(val) - deadzone) / (1.0f - deadzone));
}

void updateMouse_xy()
{
	// === 摇杆输入处理 ===
	Sint16 raw_x = SDL_GameControllerGetAxis(g_gameControllers[0], SDL_CONTROLLER_AXIS_LEFTX);
	Sint16 raw_y = SDL_GameControllerGetAxis(g_gameControllers[0], SDL_CONTROLLER_AXIS_LEFTY);

	float nx, ny;

#if USE_RADIAL_DZ
	// --- 径向死区（推荐用于 2D 移动）---
	float fx = raw_x / 32768.0f;
	float fy = raw_y / 32768.0f;
	float magnitude = sqrtf(fx * fx + fy * fy);

	if (magnitude < DEAD_ZONE) {
		nx = ny = 0.0f;
	} else {
		// 重映射有效区域到 [0, 1]
		float scale = (magnitude - DEAD_ZONE) / (1.0f - DEAD_ZONE);
		// 保持方向，缩放幅度
		if (magnitude > 0) {
			nx = (fx / magnitude) * scale;
			ny = (fy / magnitude) * scale;
		} else {
			nx = ny = 0.0f;
		}
	}
#else
	// --- 轴向死区 ---
	nx = normalize_axis(raw_x, DEAD_ZONE);
	ny = normalize_axis(raw_y, DEAD_ZONE);
#endif

	// 应用灵敏度（注意：Y 轴反向，因为屏幕坐标向下为正）
	joymouseX += nx * SENSITIVITY;
	joymouseY += ny * SENSITIVITY;  // 减号：上推摇杆 → 鼠标向上（Y 减小）

	// === 边界检测：限制在窗口内 ===
	if (joymouseX < 0) joymouseX = 0;
	if (joymouseY < 0) joymouseY = 0;
	if (joymouseX >= source_width-8) joymouseX = source_width-8;
	if (joymouseY >= source_height-8) joymouseY = source_height-8;
}

void updateMouse(int direct)
{
	switch(direct)
	{
		case SDLK_UP:
			if(joymouseY<6)
			{
				joymouseY=0;
			}
			else
			{
				joymouseY-=6;
			}
			break;
		case SDLK_DOWN:
			if(joymouseY+6>=source_height-11)
			{
				joymouseY=source_height-11;
			}
			else
			{
				joymouseY+=6;
			}
			break;
		case SDLK_LEFT:
			if(joymouseX<6)
			{
				joymouseX=0;
			}
			else
			{
				joymouseX-=6;
			}
			break;
		case SDLK_RIGHT:
			if(joymouseX+6>=source_width-8)
			{
				joymouseX=source_width-8;
			}
			else
			{
				joymouseX+=6;
			}
			break;
		
	}
}


int key2key(int k)
{
    switch (k)
    {
			case SDLK_o://右摇杆(R3)专用
				return 0xA7;
            case SDLK_r:
                return 0x7F;//#
            case SDLK_e:
                return '*';
            case SDLK_0:
                return '0';
            case SDLK_1:
                return '1';
            case SDLK_2:
                return '2';
            case SDLK_3:
                return '3';
            case SDLK_4:
                return '4';
            case SDLK_5:
                return '5';
            case SDLK_6:
                return '6';
            case SDLK_7:
                return '7';
            case SDLK_8:
                return '8';
            case SDLK_9:
                return '9';
            case SDLK_UP:
                return 0x10;
            case SDLK_DOWN:
                return 0x11;
            case SDLK_LEFT:
                return 0x0E;
            case SDLK_RIGHT:
                return 0x0F;
            case SDLK_RETURN:
                return 0xA7;
            case SDLK_q:
                return 0xA4;
            case SDLK_w:
                return 0xA5;
            case SDLK_m:
                return 0x01;
            case SDLK_n:
                return 10;
            // public static final int KEY_UP = 0x10;
            // public static final int KEY_DOWN = 0x11;
            // public static final int KEY_LEFT = 0x0E;
            // public static final int KEY_RIGHT = 0x0F;
            // public static final int KEY_FIRE = 0xA7;
            // public static final int KEY_SOFT_LEFT = 0xA4;
            // public static final int KEY_SOFT_RIGHT = 0xA5;
            // public static final int KEY_CLEAR = 0x01;
            // public static final int KEY_SEND = 10;
            default:
                return 0;
        
    }

    return 0;
    
}


void sendKey(int key, bool pressed)
{
    if (key == SDLK_UNKNOWN) return;
	emu_Emulator_pressKey(key2key(key), pressed ? 0 : 1);
}

void sendKey_Mouse(bool pressed)
{
	unsigned char bytes [5];
	bytes[0] = (char) (0x10 | pressed );

	bytes[1] = (char) (joymouseX >> 8 & 0xFF);
	bytes[2] = (char) (joymouseX & 0xFF);
	bytes[3] = (char) (joymouseY >> 8 & 0xFF);
	bytes[4] = (char) (joymouseY & 0xFF);
	
	//emu_Emulator_mouseKey
}

void sendKey_Numpad(int key , bool pressed)
{
	int newkey=0;
	switch (key)
	{
		case SDL_CONTROLLER_BUTTON_DPAD_UP:
			newkey = SDLK_2;
			break;
		case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
			newkey = SDLK_8;
			break;
		case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
			newkey = SDLK_4;
			break;
		case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
			newkey = SDLK_6;
			break;
		default:
			return;
	}

	sendKey(newkey, pressed);
}

int dpad2sdlk(int key) {
    switch (key) {
    case SDLK_UP: return game_launcher::mapped_key(input_keymap, game_launcher::PadKey::Up);
    case SDLK_DOWN: return game_launcher::mapped_key(input_keymap, game_launcher::PadKey::Down);
    case SDLK_LEFT: return game_launcher::mapped_key(input_keymap, game_launcher::PadKey::Left);
    case SDLK_RIGHT: return game_launcher::mapped_key(input_keymap, game_launcher::PadKey::Right);
    default: return joy2emu(key);
    }
}

void sendKey_Direct(int key , bool pressed)
{
	int newkey=dpad2sdlk(key);
	if(use_mouse)
	{
		updateMouse(newkey);
	}
	else
	{
		sendKey(newkey, pressed);
	}
}

void sendKey_Axis(int key , bool pressed)
{
	int newkey=dpad2sdlk(key);
	if(!use_mouse){
		sendKey(newkey, pressed);
	}
}

void update_direction_from_stick() {
    bool new_up    = (left_y < -STICK_DEAD_ZONE);
    bool new_down  = (left_y >  STICK_DEAD_ZONE);
    bool new_left  = (left_x < -STICK_DEAD_ZONE);
    bool new_right = (left_x >  STICK_DEAD_ZONE);

    // 检测“按下”（从 false → true）
    if (new_up && !up){
		printf("UP pressed\n");
		sendKey_Axis(SDLK_UP, true);
	}    
    if (new_down && !down){
		printf("DOWN pressed\n");
		sendKey_Axis(SDLK_DOWN, true);
	} 
    if (new_left && !left){
		printf("LEFT pressed\n");
		sendKey_Axis(SDLK_LEFT, true);
	} 
    if (new_right && !right)
	{
		printf("RIGHT pressed\n");
		sendKey_Axis(SDLK_RIGHT, true);
	} 

    // 检测“释放”（从 true → false）
    if (!new_up && up){
		printf("UP released\n");
		sendKey_Axis(SDLK_UP, false);
	}    
    if (!new_down && down){
		printf("DOWN released\n");
		sendKey_Axis(SDLK_DOWN, false);
	} 
    if (!new_left && left){
		printf("LEFT released\n");
		sendKey_Axis(SDLK_LEFT, false);
	} 
    if (!new_right && right){
		printf("RIGHT released\n");
		sendKey_Axis(SDLK_RIGHT, false);
	} 

    // 更新状态
    up    = new_up;
    down  = new_down;
    left  = new_left;
    right = new_right;
}

void AddController(int joystick_index) {
    if (SDL_IsGameController(joystick_index)) {
        SDL_GameController* gc = SDL_GameControllerOpen(joystick_index);
        if (gc) {
            SDL_JoystickID instance_id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(gc));
            g_gameControllers[instance_id] = gc;
            std::cout << "手柄已连接: " << SDL_GameControllerName(gc) << " (ID: " << instance_id << ")\n";
        } else {
            std::cerr << "无法打开手柄: " << SDL_GetError() << "\n";
        }
    } else {
        std::cout << "设备 " << joystick_index << " 不是有效的 Game Controller\n";
    }
}

void RemoveController(SDL_JoystickID instance_id) {
    auto it = g_gameControllers.find(instance_id);
    if (it != g_gameControllers.end()) {
        SDL_GameControllerClose(it->second);
        g_gameControllers.erase(it);
        std::cout << "手柄已断开 (ID: " << instance_id << ")\n";
    }
}


void init_gbm()
{
	gbm_surface=NULL;
	gbm_device=NULL;
	g_device_fd=0;

	g_device_fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	std::cout << "g_device_fd:"<<g_device_fd<<std::endl;
	res = drmModeGetResources(g_device_fd);

    // connector = drmModeGetConnector(g_device_fd, res->connectors[1]);
    // encoder = drmModeGetEncoder(g_device_fd, res->encoders[2]);
    // crtc = drmModeGetCrtc(g_device_fd, res->crtcs[1]);

	for (int i = 0; i < res->count_connectors; i++) {
		connector = drmModeGetConnector(g_device_fd, res->connectors[i]);
		
		if (connector->connection == DRM_MODE_CONNECTED) {  
            printf("Connector %d (type %d, status %d) supports:\n",  
                   i, connector->connector_type, connector->connection);  
            for (int j = 0; j < connector->count_modes; j++) {  
                printf("  Mode %d: %dx%d, flag: 0x%08x\n",  
                       j, connector->modes[j].hdisplay, connector->modes[j].vdisplay,  
                       connector->modes[j].flags);  
            }  
        }  

		// find a connected connection
		if (connector->connection == DRM_MODE_CONNECTED)
			break;

		drmFree(connector);
		connector = NULL;
	}

	encoder = drmModeGetEncoder(g_device_fd, connector->encoder_id);
	crtc = drmModeGetCrtc(g_device_fd, encoder->crtc_id);

	//drmSetMaster(g_device_fd);
	gbm_device = gbm_create_device(g_device_fd);
	uint32_t surface_fmt = GBM_FORMAT_ARGB8888;//flip
	if (!gbm_device_is_format_supported(gbm_device, surface_fmt, GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING)) {
        std::cout<<"GBM surface format not supported. Trying anyway."<<std::endl;
    }
	
	gbm_surface=gbm_surface_create(gbm_device, crtc->mode.hdisplay, crtc->mode.vdisplay, surface_fmt, GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
		
	std::cout<<"gbm_surface: "<<gbm_surface<<std::endl;
}

uint32_t getUid(const std::string &path)
{
	std::ifstream file(path);  
    if (!file.is_open()) {  
        std::cerr << "Error opening file" << std::endl;  
        return 1;  
    }  
  
    std::string line;
	uint32_t uid;
	try {
		std::getline(file, line);
		//std::cout<<"line: "<<line<<std::endl;
		uid = atoi(line.c_str());
	} catch (const std::exception& e) {  
		std::cerr << "Error converting line to integer: " << e.what() << std::endl;  
	}

	return uid;
}

void cleanup()
{
	if(g_joystick)
	{
		SDL_JoystickClose(g_joystick);
	}

	// 清理所有手柄
    for (auto& pair : g_gameControllers) {
        SDL_GameControllerClose(pair.second);
    }
    g_gameControllers.clear();

	gbm_surface_destroy(gbm_surface);
	drmModeFreeCrtc(crtc);
	drmModeFreeEncoder(encoder);
    drmModeFreeConnector(connector);
	drmModeFreeResources(res);
    gbm_device_destroy(gbm_device);
    close(g_device_fd);

	SDL_Quit();
}

//app: 7Days, uid: 0xE534CAFF
int main(int argc, char *argv[]){

	if(argc<2)
	{
		printf("用法: ./natvie type arg1 arg2...\n");
		return 0;
	}

	readResolutionAdvanced("size.cfg", display_width, display_height);

	int type=atoi(argv[1]);
	emu_Emulator_setDirectory(".");
	init_gbm();
	
	uint32_t uid=0xE534CAFF;//默认是7夜
	switch(type)
	{
		case 0://安装固件：rom地址,pkg地址
			emu_Emulator_startNative_install(argv[2],argv[3]);
			return 0;
			
		case 1://安装app：app地址
			emu_Emulator_startNative();
			emu_Emulator_installApp(argv[2]);
			
			return 0;
		case 2://启动app：app uid
			uid=atoi(argv[2]);
			emu_Emulator_startNative();

			emu_Emulator_setScreenParams(0xFF4F4F4F, 100.0f, 1, 2);
			emu_Emulator_surfaceChanged((void *)gbm_surface, display_width, display_height);
			emu_Emulator_launchApp(uid);
			break;
		case 3://只是查看信息，更新.st启动文件，sis游戏与ngage1游戏需要分别更新
			emu_Emulator_startNative();
			emu_Emulator_getDeviceFirmwareCodes();
			emu_Emulator_getDevices();
			emu_Emulator_setCurrentDevice(atoi(argv[2]),true);
			getApps(argv[3]);
			return 0;
		case 4://通过.st文件启动app，并且带旋转，带设备id
			{
				std::string path = argv[2];
				uid=getUid(path);
				if(argc==3)
				{
					emu_Emulator_startNative();
				}
				else if(argc==4)
				{
					emu_Emulator_startNative(atoi(argv[3]));
				}
				else if(argc==5)
				{
					emu_Emulator_startNative(atoi(argv[3]));
					emu_Emulator_setCurrentDevice(atoi(argv[4]),true);
				}

				
				
				emu_Emulator_setScreenParams(0xFF4F4F4F, 100.0f, 1, 2);
				emu_Emulator_surfaceChanged((void *)gbm_surface, display_width, display_height);
				emu_Emulator_launchApp(uid);
			}
			break;
		case 5://扫描固件
			emu_Emulator_rescanDevices();
			return 0;
	}


	if(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) < 0) 
	{
		std::cout<<"SDL无法初始化! SDL_Error: "<<SDL_GetError()<<std::endl;
		exit(0);
	}

	SDL_GameControllerEventState(SDL_ENABLE);
    // 检测启动时已连接的手柄
    int num_joysticks = SDL_NumJoysticks();
    for (int i = 0; i < num_joysticks; ++i) {
		// 获取 GUID
        SDL_JoystickGUID guid = SDL_JoystickGetDeviceGUID(i);
        
        // 转为字符串（格式：00000000000000000000000000000000）
        char guid_str[33];
        SDL_JoystickGetGUIDString(guid, guid_str, sizeof(guid_str));

        const char* name = SDL_JoystickNameForIndex(i);
        printf("Joystick %d: %s\n", i, name);
        printf("  GUID: %s\n", guid_str);
		
        AddController(i);
    }
	
	loadConfig();

	SDL_Event e;
	//SDL_EnableKeyRepeat(200, 20);
	while (capturing)
	{
		if (SDL_WaitEvent(&e))
		// while(SDL_PollEvent(&event)!= 0)
		{
			switch (e.type)
			{
				case SDL_QUIT:
					capturing = false;
					sendKey(-1, true);
					//continue;
					break;
				case SDL_CONTROLLERDEVICEADDED:
					//e.cdevice.which 在 CONTROLLERDEVICEADDED/REMOVED 事件中 就是 Instance ID（不是 device index)
					//实际上：SDL 允许将 instance ID 作为 "virtual index" 传入 SDL_GameControllerOpen
					//这是 SDL2 的特殊行为：支持用 instance ID 打开
                    std::cout << "检测到新手柄插入\n";
					//先判断是否已经打开了
					if (g_gameControllers.find(e.cdevice.which) == g_gameControllers.end()) {
						AddController(e.cdevice.which);
					}
                    
                    break;

                case SDL_CONTROLLERDEVICEREMOVED:
                    std::cout << "手柄被拔出\n";
                    rotation_chord.remove(e.cdevice.which);
                    RemoveController(e.cdevice.which);
                    break;
				
				case SDL_KEYDOWN:
				case SDL_KEYUP:
				{
					// printf("keycode: 0x%x name: %s state: %d\n",event.key.keysym.sym,SDL_GetKeyName(event.key.keysym.sym),event.key.state);
					// fflush(stdout);
					
					// int key = e.key.keysym.sym;
					// if(key==SDLK_UP)//上
					// {
					// 	if(rotate==1)
					// 	{
					// 		key=SDLK_RIGHT;
					// 	}
					// 	else if(rotate==2)
					// 	{
					// 		key=SDLK_LEFT;
					// 	}
						
					// 	if(use_mouse && e.key.state == SDL_PRESSED)
					// 	{
					// 		updateMouse(key);
					// 	}
						
					// }
					// else if(key==SDLK_DOWN)//下
					// {
					// 	if(rotate==1)
					// 	{
					// 		key=SDLK_LEFT;
					// 	}
					// 	else if(rotate==2)
					// 	{
					// 		key=SDLK_RIGHT;
					// 	}
					// 	if(use_mouse && e.key.state == SDL_PRESSED)
					// 	{
					// 		updateMouse(key);
					// 	}
					// }
					// else if(key==SDLK_LEFT) //左
					// {
					// 	if(rotate==1)
					// 	{
					// 		key=SDLK_UP;
					// 	}
					// 	else if(rotate==2)
					// 	{
					// 		key=SDLK_DOWN;
					// 	}
					// 	if(use_mouse && e.key.state == SDL_PRESSED)
					// 	{
					// 		updateMouse(key);
					// 	}
					// }
					// else if(key==SDLK_RIGHT) //右
					// {
					// 	if(rotate==1)
					// 	{
					// 		key=SDLK_DOWN;
					// 	}
					// 	else if(rotate==2)
					// 	{
					// 		key=SDLK_UP;
					// 	}
					// 	if(use_mouse && e.key.state == SDL_PRESSED)
					// 	{
					// 		updateMouse(key);
					// 	}
					// }
					
					// if(!use_mouse)
					// {
					// 	sendKey(key, e.key.state == SDL_PRESSED);
					// }
				}
				break;

				case SDL_CONTROLLERAXISMOTION: {
                    Sint16 value = e.caxis.value;
					const char* axis_name = "";
					
					switch (e.caxis.axis) {
						case SDL_CONTROLLER_AXIS_LEFTX://左摇杆用于控制方向
							left_x = value;
							update_direction_from_stick();
							axis_name = "Left Stick X";
							break;
						case SDL_CONTROLLER_AXIS_LEFTY:
							left_y = value;
							update_direction_from_stick();
							axis_name = "Left Stick Y";
							break;
						case SDL_CONTROLLER_AXIS_RIGHTX:
							axis_name = "Right Stick X";
							break;
						case SDL_CONTROLLER_AXIS_RIGHTY:
							axis_name = "Right Stick Y";
							break;
						case SDL_CONTROLLER_AXIS_TRIGGERLEFT:
						{
							if (!left_trigger_active && value > TRIGGER_PRESS_THRESHOLD) {
								left_trigger_active = true;
								printf("Left Trigger PRESSED (value=%d)\n", value);
								// 在这里执行“按下”逻辑
								sendKey(joy2emu(SDL_AXIS_TRIGGERLEFT),true);
							}
							else if (left_trigger_active && value < TRIGGER_RELEASE_THRESHOLD) {
								left_trigger_active = false;
								printf("Left Trigger RELEASED (value=%d)\n", value);
								// 在这里执行“释放”逻辑
								sendKey(joy2emu(SDL_AXIS_TRIGGERLEFT),false);
							}
						
							axis_name = "Left Trigger";
							break;
						}
						case SDL_CONTROLLER_AXIS_TRIGGERRIGHT:
						{
							if (!right_trigger_active && value > TRIGGER_PRESS_THRESHOLD) {
								right_trigger_active = true;
								printf("Right Trigger PRESSED (value=%d)\n", value);
								sendKey(joy2emu(SDL_AXIS_TRIGGERRIGHT),true);
							}
							else if (right_trigger_active && value < TRIGGER_RELEASE_THRESHOLD) {
								right_trigger_active = false;
								printf("Right Trigger RELEASED (value=%d)\n", value);
								sendKey(joy2emu(SDL_AXIS_TRIGGERRIGHT),false);
							}
						
							axis_name = "Right Trigger";
							break;
						}
						default:
							axis_name = "Unknown Axis";
					}
					
					//printf("axis_name: %s value:%d\n", axis_name, e.caxis.value);
					
					break;
                }
				

                case SDL_CONTROLLERBUTTONDOWN:
                case SDL_CONTROLLERBUTTONUP: {
                    const bool pressed = e.cbutton.state == SDL_PRESSED;
                    if (e.cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE) {
                        if (pressed) { capturing = false; sendKey(-1, true); }
                    } else {
                        const auto chord = rotation_chord.handle(e.cbutton.which, e.cbutton.button, pressed);
                        if (chord == game_launcher::ChordAction::Rotate) {
                            rotate = (rotate + 1) % 4;
                            emu_Emulator_rotate(90 * rotate);
                        }
                        if (chord != game_launcher::ChordAction::Mapped) break;
                        const int key = joy2emu(e.cbutton.button);
                        if (key) sendKey(key, pressed);
                    }
                    break;
                }

				case SDL_JOYAXISMOTION:
				case SDL_JOYHATMOTION:
				case SDL_JOYBUTTONDOWN:
    		    case SDL_JOYBUTTONUP:
					break;
				
				default:
					//printf("未知事件:event type 0x%x \n",e.type);
					//fflush(stdout);
					break;
				
				
			}//switch
		}//if
	}//while

	cleanup();

    return 0;
}