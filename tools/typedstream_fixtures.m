// Writes tests/fixtures/*.typedstream: NSAttributedString bodies archived with
// NSArchiver, the format Messages stores in message.attributedBody, so the
// decoder's tests use synthetic text rather than private messages.
//     clang -fobjc-arc -framework Foundation tools/typedstream_fixtures.m -o out/fixtures && out/fixtures
#import <Foundation/Foundation.h>

static void write_fixture(NSString *name, NSString *text)
{
    NSAttributedString *body = [[NSAttributedString alloc] initWithString:text
        attributes:@{ @"__kIMMessagePartAttributeName" : @0 }];
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    NSData *data = [NSArchiver archivedDataWithRootObject:body];
    NSString *path = [NSString stringWithFormat:@"tests/fixtures/%@.typedstream", name];
    [data writeToFile:path atomically:YES];
    [text writeToFile:[path stringByAppendingString:@".txt"] atomically:YES encoding:NSUTF8StringEncoding error:nil];
}

int main(void)
{
    write_fixture(@"ascii", @"Hello from imcg");
    write_fixture(@"norwegian", @"Blåbærsyltetøy på Ærø");
    write_fixture(@"emoji", @"Takk 👍🏽");
    write_fixture(@"long", [@"" stringByPaddingToLength:300 withString:@"0123456789" startingAtIndex:0]);
    write_fixture(@"very_long", [@"" stringByPaddingToLength:70000 withString:@"abcdefghij" startingAtIndex:0]);
    return 0;
}
