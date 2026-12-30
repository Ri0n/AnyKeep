#include "printservice.h"

#include <QCoreApplication>

#import <AppKit/AppKit.h>
#import <PDFKit/PDFKit.h>

namespace AnyKeep {

PrintOutcome printNativePdf(const QString &path)
{
    @autoreleasepool {
        NSString *name = [NSString stringWithUTF8String:path.toUtf8().constData()];
        PDFDocument *pdf = [[PDFDocument alloc] initWithURL:[NSURL fileURLWithPath:name]];
        if (!pdf)
            return {PrintResult::Failed, QCoreApplication::translate("PrintService", "Could not open the printable PDF.")};
        NSPrintOperation *operation = [pdf printOperationForPrintInfo:[NSPrintInfo sharedPrintInfo]
                                                        scalingMode:kPDFPrintPageScaleToFit
                                                         autoRotate:YES];
        if (!operation) {
            [pdf release];
            return {PrintResult::Unavailable, {}};
        }
        [operation setShowsPrintPanel:YES];
        [operation setShowsProgressPanel:YES];
        const bool printed = [operation runOperation];
        [pdf release];
        return {printed ? PrintResult::Completed : PrintResult::Cancelled, {}};
    }
}

} // namespace AnyKeep
