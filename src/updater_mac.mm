// Vox Studio - mises à jour : partie macOS (téléchargement, remplacement du bundle .app)
#import <Foundation/Foundation.h>
#include "updater.h"
#include <unistd.h>

bool Updater::httpGet(const std::string& url, std::vector<char>& out, std::string& err, std::atomic<float>* progress) {
    NSURL* u = [NSURL URLWithString:[NSString stringWithUTF8String:url.c_str()]];
    if (!u) { err = "adresse invalide"; return false; }
    NSMutableURLRequest* req = [NSMutableURLRequest requestWithURL:u cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:60];
    [req setValue:@"VoxStudio/" VOX_VERSION forHTTPHeaderField:@"User-Agent"];
    __block NSData* data = nil; __block NSInteger code = 0; __block NSError* error = nil;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    NSURLSessionDataTask* t = [[NSURLSession sharedSession] dataTaskWithRequest:req completionHandler:^(NSData* d, NSURLResponse* r, NSError* e) {
        data = d; error = e;
        if ([r isKindOfClass:[NSHTTPURLResponse class]]) code = ((NSHTTPURLResponse*)r).statusCode;
        dispatch_semaphore_signal(sem);
    }];
    [t resume];
    while (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 200 * NSEC_PER_MSEC)) != 0) {
        if (progress && t.countOfBytesExpectedToReceive > 0) *progress = (float)t.countOfBytesReceived / (float)t.countOfBytesExpectedToReceive;
    }
    if (error || !data) { err = "pas de connexion Internet"; return false; }
    if (code == 404) { err = "aucune version publiée"; return false; }
    if (code != 200) { err = "erreur serveur " + std::to_string((long)code); return false; }
    out.assign((const char*)data.bytes, (const char*)data.bytes + data.length);
    return true;
}

static NSString* oldBundlePath() {
    return [NSTemporaryDirectory() stringByAppendingPathComponent:@"VoxStudio.old.app"];
}

void Updater::cleanupOld() {
    [[NSFileManager defaultManager] removeItemAtPath:oldBundlePath() error:nil];
}

bool Updater::installPackage(const std::vector<char>& data, std::string& err) {
    NSFileManager* fm = [NSFileManager defaultManager];
    NSString* bundle = [[NSBundle mainBundle] bundlePath];
    if (![bundle.pathExtension isEqualToString:@"app"]) { err = "Vox Studio ne tourne pas depuis son application"; return false; }
    if (data.size() < 100000 || data[0] != 'P' || data[1] != 'K') { err = "fichier téléchargé invalide"; return false; }
    NSString* tmp = [NSTemporaryDirectory() stringByAppendingPathComponent:[[NSUUID UUID] UUIDString]];
    [fm createDirectoryAtPath:tmp withIntermediateDirectories:YES attributes:nil error:nil];
    NSString* zip = [tmp stringByAppendingPathComponent:@"update.zip"];
    if (![[NSData dataWithBytes:data.data() length:data.size()] writeToFile:zip atomically:YES]) { err = "écriture impossible"; return false; }
    NSTask* unzip = [[NSTask alloc] init];
    unzip.launchPath = @"/usr/bin/ditto";
    unzip.arguments = @[@"-x", @"-k", zip, tmp];
    @try { [unzip launch]; [unzip waitUntilExit]; } @catch (NSException*) { err = "décompression impossible"; return false; }
    NSString* fresh = [tmp stringByAppendingPathComponent:@"VoxStudio.app"];
    if (unzip.terminationStatus != 0 || ![fm fileExistsAtPath:[fresh stringByAppendingPathComponent:@"Contents/MacOS/VoxStudio"]]) { err = "archive invalide"; return false; }
    // L'appli en cours peut être déplacée : on met l'ancienne de côté puis on installe la nouvelle à sa place
    NSString* old = oldBundlePath();
    [fm removeItemAtPath:old error:nil];
    NSError* e = nil;
    if (![fm moveItemAtPath:bundle toPath:old error:&e]) { err = "remplacement impossible (droits du dossier ?)"; return false; }
    if (![fm moveItemAtPath:fresh toPath:bundle error:&e]) {
        [fm moveItemAtPath:old toPath:bundle error:nil];   // retour arrière
        err = "installation impossible"; return false;
    }
    [fm removeItemAtPath:tmp error:nil];
    return true;
}

bool Updater::relaunch() {
    NSString* bundle = [[NSBundle mainBundle] bundlePath];
    NSTask* t = [[NSTask alloc] init];
    t.launchPath = @"/usr/bin/open";
    t.arguments = @[@"-n", bundle, @"--args", @"--updated"];
    @try { [t launch]; } @catch (NSException*) { return false; }
    return true;
}
